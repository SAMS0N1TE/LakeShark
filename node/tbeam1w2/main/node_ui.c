#include "node_ui_int.h"
#include "node_watch.h"
#include "node_napp.h"
#include "node_pins.h"
#include "node_apps.h"
#include "node_pad.h"
#include "node_sd.h"
#include "font5x7.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
static portMUX_TYPE log_mux = portMUX_INITIALIZER_UNLOCKED;
#define LOG_LOCK() portENTER_CRITICAL(&log_mux)
#define LOG_UNLOCK() portEXIT_CRITICAL(&log_mux)
#else
#define EXT_RAM_BSS_ATTR
#define LOG_LOCK() ((void)0)
#define LOG_UNLOCK() ((void)0)
#endif

const mode_def_t MODES[MD_N] = {
    [MD_READ] = {"READ", "READ", A_SUB, &IC_FISHI, CP_SUB, MK_SCREEN},
    [MD_ANLZ] = {"FREQ ANALYZER", "ANLZ", A_SUB, &IC_SPEC, CP_SUB, MK_SCREEN},
    [MD_WATCH] = {"WATCH", "WATCH", A_SUB, &IC_MASTS, CP_SUB, MK_SCREEN},
    [MD_SCAN] = {"SCANNER", "SCAN", A_SUB, &IC_HOP, CP_SUB, MK_SCREEN},
    [MD_SAVED] = {"SAVED", "SAVED", A_SUB, &IC_SAVE, CP_SUB, MK_SCREEN},
    [MD_NODES] = {"NODES", "NODES", A_MESH, &IC_MESH, CP_MESH, MK_SCREEN},
    [MD_PKTS] = {"PACKETS", "PKTS", A_MESH, &IC_LINES, CP_MESH, MK_SCREEN},
    [MD_BLE] = {"BLE ADVERTS", "BLE", A_24, &IC_BLE, CP_24, MK_SCREEN},
    [MD_ZB] = {"ZIGBEE", "ZB", A_24, &IC_MESH, CP_24, MK_SCREEN},
    [MD_ANLZ24] = {"ANALYZER", "2.4G", A_24, &IC_SPEC, CP_24, MK_SCREEN},
    [MD_DRIVE] = {"OVERVIEW", "DRIVE", A_WD, &IC_RADAR, CP_WD, MK_SCREEN},
    [MD_APS] = {"WIFI APS", "APS", A_WD, &IC_WIFI, CP_WD, MK_SCREEN},
    [MD_WDWATCH] = {"WATCH", "2.4 WATCH", A_WD, &IC_EYE, CP_WD, MK_SCREEN},
    [MD_WFOUND] = {"FOUND", "FOUND", A_WD, &IC_EYE, CP_WD, MK_SCREEN},
    [MD_DEVS] = {"BLE DEVICES", "DEVS", A_WD, &IC_BLE, CP_WD, MK_SCREEN},
    [MD_POS] = {"POSITION", "GPS", A_GPS, &IC_SAT, CP_GPS, MK_SCREEN},
    [MD_WPTS] = {"WAYPOINTS", "WPTS", A_GPS, &IC_PIN, CP_GPS, MK_SCREEN},
    [MD_MARK] = {"MARK HERE", "MARK", A_GPS, &IC_STAR, CP_GPS, MK_ACTION},
    [MD_MOUSE] = {"MOUSE", "MOUSE", A_PAD, &IC_ARROW, CP_PAD, MK_ACTION},
    [MD_VOL] = {"PC VOLUME", "VOL", A_PAD, &IC_KNOB, CP_PAD, MK_ACTION},
    [MD_KEYS] = {"MEDIA KEYS", "MEDIA", A_PAD, &IC_CROSS, CP_PAD, MK_ACTION},
    [MD_TUNE] = {"TUNE DIAL", "TUNE", A_PAD, &IC_KNOB, CP_PAD, MK_ACTION},
    [MD_NAP] = {"SD APPS", "APPS", A_APPS, &IC_GRID, CP_NONE, MK_SCREEN},
    [MD_LOG] = {"LOG", "LOG", A_LOG, &IC_LINES, CP_NONE, MK_SCREEN},
    [MD_STATUS] = {"STATUS", "SYS", A_SET, &IC_CHIP, CP_DEVICE, MK_SCREEN},
    [MD_POWER] = {"POWER", "POWER", A_SET, &IC_BATT, CP_DEVICE, MK_SCREEN},
    [MD_STORAGE] = {"STORAGE", "SD", A_SET, &IC_DISK, CP_DEVICE, MK_SCREEN},
    [MD_DEVICE] = {"DEVICE", "DEV", A_SET, &IC_GEAR, CP_DEVICE, MK_CFG},
    [MD_DESK] = {"DESKTOP", "DESK", A_SET, &IC_STAR, CP_DESK, MK_CFG},
    [MD_ORDER] = {"MAIN MENU", "ORDER", A_SET, &IC_LINES, CP_NONE, MK_ORDER},
    [MD_KEYMAP] = {"BUTTONS", "BTNS", A_SET, &IC_KEY, CP_KEYS, MK_CFG},
    [MD_LINK] = {"P4 LINK", "LINK", A_MESH, &IC_ANT, CP_MESH, MK_SCREEN},
    [MD_DRLIST] = {"LIST", "DRONES", A_DRONE, &IC_LINES, CP_DRONE, MK_SCREEN},
    [MD_DRRADAR] = {"RADAR", "RADAR", A_DRONE, &IC_RADAR, CP_DRONE, MK_SCREEN},
    [MD_NAPP] = {"SD APP", "APP", A_APPS, &IC_CHIP, CP_NONE, MK_SCREEN},
    [MD_PINS] = {"PINS", "PINS", A_SET, &IC_PIN, CP_PINS, MK_CFG},
    [MD_PAGERS] = {"LISTEN", "PAGERS", A_PAGERS, &IC_MASTS, CP_PAGERS, MK_SCREEN},
    [MD_METERS] = {"LISTEN", "METERS", A_METERS, &IC_SPEC, CP_METERS, MK_SCREEN},
    [MD_PGSCAN] = {"SCAN", "PG SCAN", A_PAGERS, &IC_MASTS, CP_PAGERS, MK_SCREEN},
    [MD_MSCAN] = {"SCAN", "MT SCAN", A_METERS, &IC_SPEC, CP_METERS, MK_SCREEN},
    [MD_MAP] = {"MAP", "MAP", A_GPS, &IC_PIN, CP_GPS, MK_SCREEN},
    [MD_MAP_HOME] = {"MAP HOME", "MAP HOME", A_SET, &IC_PIN, CP_NONE, MK_SCREEN},
    [MD_BURSTS] = {"BURSTS", "BURSTS", A_SUB, &IC_SPEC, CP_SUB, MK_SCREEN},
};

const app_def_t APPS_DEF[A_N] = {
    [A_SUB] = {"SUB-GHZ", "SUB", &IC_SUB, {MD_READ, MD_ANLZ, MD_WATCH, MD_SCAN, MD_SAVED, MD_BURSTS}, 6, CP_SUB},
    [A_MESH] = {"LORA MESH", "MESH", &IC_MESH, {MD_NODES, MD_PKTS, MD_LINK}, 3, CP_MESH},
    [A_24] = {"2.4 GHZ", "2.4", &IC_BLE, {MD_BLE, MD_ZB, MD_ANLZ24}, 3, CP_24},
    [A_WD] = {"WARDRIVE", "WD", &IC_WIFI, {MD_DRIVE, MD_APS, MD_DEVS, MD_WDWATCH, MD_WFOUND}, 5, CP_WD},
    [A_GPS] = {"GPS", "GPS", &IC_SAT, {MD_POS, MD_WPTS, MD_MARK, MD_MAP}, 4, CP_GPS},
    [A_PAD] = {"REMOTE", "PAD", &IC_PADI, {MD_MOUSE, MD_VOL, MD_KEYS, MD_TUNE}, 4, CP_PAD},
    [A_APPS] = {"SD APPS", "APPS", &IC_GRID, {MD_NAP}, 1, CP_NONE},
    [A_LOG] = {"LOG", "LOG", &IC_LINES, {MD_LOG}, 1, CP_NONE},
    [A_SET] = {"SETTINGS", "SET", &IC_GEAR, {MD_STATUS, MD_POWER, MD_STORAGE, MD_DEVICE, MD_DESK, MD_ORDER, MD_KEYMAP, MD_PINS, MD_MAP_HOME}, 9, CP_NONE},
    [A_BUG] = {"BUG HUNT", "BUG", &IC_BUG, {MD_NAPP}, 1, CP_NONE},   /* the SD app BUGHUNT (SDK.md) */
    [A_DRONE] = {"DRONES", "DRN", &IC_DRONE, {MD_DRLIST, MD_DRRADAR}, 2, CP_DRONE},
    [A_PAGERS] = {"PAGERS", "PGR", &IC_MASTS, {MD_PGSCAN, MD_PAGERS}, 2, CP_PAGERS},
    [A_METERS] = {"METERS", "MTR", &IC_SPEC, {MD_MSCAN, MD_METERS}, 2, CP_METERS},
};

static EXT_RAM_BSS_ATTR char log_lines[LOGN][22];
static unsigned log_head, log_count;
void ui_log(const char *s)
{
    LOG_LOCK();
    log_head = (log_head + 1) % LOGN;
    strncpy(log_lines[log_head], s, sizeof(log_lines[0]) - 1);
    log_lines[log_head][sizeof(log_lines[0]) - 1] = 0;
    log_count++;
    LOG_UNLOCK();
}
unsigned log_snapshot(char out[LOGN][22])
{
    LOG_LOCK();
    memcpy(out, log_lines, sizeof(log_lines));
    const unsigned n = log_count;
    LOG_UNLOCK();
    return n;
}
unsigned log_total(void)
{
    LOG_LOCK();
    const unsigned n = log_count;
    LOG_UNLOCK();
    return n;
}

uint32_t t_event, t_cmd, t_burst, t_ap, t_bl, t_key[WATCH_MAX], t_pass, t_log, t_tag, t_link, t_uijob;
char ap_old[8], bl_old[8];
unsigned swim;
int pk_col = -1;
uint32_t pk_t;
uint32_t ch_t[14];
#define BUBBLES 4
static uint32_t bubble_t[BUBBLES];
static int bubble_x[BUBBLES], bubble_y[BUBBLES];
static bool link_toast;

typedef struct {
    uint32_t events, cmds, bursts, aps, bls, keyups[WATCH_MAX], pass, log_n;
    bool link;
    char tag[24];
} seen_t;
static seen_t seen;
static bool seen_ok;
static uint16_t ch_seen[14];
static int8_t pk_seen[SV_BINS];

static void watch_events(uint32_t now)
{
    const bool lk = link_up();
    const unsigned logn = log_total();
    if(!seen_ok) {
        seen.events = V.events; seen.cmds = V.cmds; seen.bursts = V.xt_bursts; seen.aps = V.wf_aps; seen.bls = V.bl_devs;
        seen.pass = V.sv_pass; seen.link = lk; seen.log_n = logn;
        for(int i = 0; i < WATCH_MAX; i++) seen.keyups[i] = V.w[i].keyups;
        memcpy(ch_seen, V.wf_ch, sizeof(ch_seen));
        memcpy(pk_seen, V.sv_pk, sizeof(pk_seen));
        snprintf(seen.tag, sizeof(seen.tag), "%s", V.tag_last);
        snprintf(ap_old, sizeof(ap_old), "%u", V.wf_aps);
        snprintf(bl_old, sizeof(bl_old), "%u", V.bl_devs);
        seen_ok = true;
        return;
    }
    if(V.events != seen.events) {
        const unsigned d = V.events - seen.events;
        swim += d > 6 ? 6 : d;
        t_event = now;
        seen.events = V.events;
    }
    if(V.cmds != seen.cmds) {
        for(int b = 0; b < BUBBLES; b++)
            if(!fresh(bubble_t[b], now, 1400)) { bubble_t[b] = now; bubble_x[b] = -1; break; }
        t_cmd = now;
        seen.cmds = V.cmds;
    }
    if(V.xt_bursts != seen.bursts) { t_burst = now; seen.bursts = V.xt_bursts; }
    if(V.wf_aps != seen.aps) { snprintf(ap_old, sizeof(ap_old), "%u", (unsigned)seen.aps); t_ap = now; seen.aps = V.wf_aps; }
    if(V.bl_devs != seen.bls) { snprintf(bl_old, sizeof(bl_old), "%u", (unsigned)seen.bls); t_bl = now; seen.bls = V.bl_devs; }
    for(int c = 0; c < 14; c++) {
        if(V.wf_ch[c] > ch_seen[c]) { ch_t[c] = now; ch_seen[c] = V.wf_ch[c]; }
        else if(V.wf_ch[c] < ch_seen[c]) ch_seen[c] = V.wf_ch[c];
    }
    for(int i = 0; i < WATCH_MAX; i++)
        if(V.w[i].keyups != seen.keyups[i]) { t_key[i] = now; seen.keyups[i] = V.w[i].keyups; }
    if(V.sv_pass != seen.pass) {
        int best = -1, bv = -128;
        for(int c = 0; c < SV_BINS; c++)
            if(V.sv_pk[c] > pk_seen[c] + 2 && V.sv_pk[c] > bv) { bv = V.sv_pk[c]; best = c; }
        if(best >= 0) { pk_t = now; pk_col = best; }
        memcpy(pk_seen, V.sv_pk, sizeof(pk_seen));
        t_pass = now; seen.pass = V.sv_pass;
    }
    if(logn != seen.log_n) { t_log = now; seen.log_n = logn; }
    if(strncmp(V.tag_last, seen.tag, sizeof(seen.tag) - 1)) {
        snprintf(seen.tag, sizeof(seen.tag), "%s", V.tag_last);
        if(V.tag_last[0]) t_tag = now;
    }
    if(lk != seen.link) { t_link = now; seen.link = lk; link_toast = true; }
}

enum { L_DESK, L_MENU, L_APP, L_MODE, L_INFO, L_CFG, L_ORDER };
static int lvl = L_DESK;
static int cur_app = A_SUB, cur_md = MD_READ;
static int desk_cur;
static int menu_cur, menu_top;
static int app_cur[A_N], app_top[A_N];
static int cfg_pg = CP_NONE, cfg_cur, cfg_top, cfg_ret = L_DESK;
static uint8_t cfg_cur_pg[CP_N];
static int ord_cur, ord_top;
static bool ord_hold;
static uint32_t t_switch;
static int switch_dir;
static EXT_RAM_BSS_ATTR uint8_t prev_fb[W * H / 8];
#define SLIDE_MS 200u

int ui_level(void) { return lvl; }
bool ui_info_active(void) { return lvl == L_INFO; }
int ui_cur_mode(void) { return cur_md; }
void ui_commit(uint32_t now) { cfg_mark(CFGD_MAIN, now); }
int ui_fav_count(void)
{
    int n = 0;
    for(int i = 0; i < CFG_FAVS; i++) if(CFG.fav[i] && CFG.fav[i] <= MD_N) n++;
    return n;
}
int oled_bright_level(int i)
{
    static const int L[4] = {24, 96, 207, 255};
    return L[i < 0 ? 0 : i > 3 ? 3 : i];
}
const char *job_word(void) { return upper(job_name(job_current())); }
void ui_emit(const char *fmt, ...)
{
    char b[NODE_LINE_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    node_emit("%s", b);
}

static bool toast_held;
static void slide(int dir, uint32_t now)
{
    toast_dismiss(now);
    if(toast_held) { t_switch = 0; return; }
    memcpy(prev_fb, ui_fb, sizeof(prev_fb));
    switch_dir = dir;
    t_switch = now ? now : 1;
}
static void compose_slide(float a)
{
    static EXT_RAM_BSS_ATTR uint8_t cur[W * H / 8];
    memcpy(cur, ui_fb, sizeof(cur));
    const float e = 1.0f - (1.0f - a) * (1.0f - a);
    const int off = (int)(e * (float)W);
    for(int x = 0; x < W; x++) {
        int sx;
        const uint8_t *src;
        if(switch_dir > 0) { sx = x + off; src = sx < W ? prev_fb : cur; if(sx >= W) sx -= W; }
        else { sx = x - off; src = sx >= 0 ? prev_fb : cur; if(sx < 0) sx += W; }
        for(int p = 0; p < H / 8; p++) ui_fb[p * W + x] = src[p * W + sx];
    }
    vline(switch_dir > 0 ? W - off : off, 10, H - 1, true);
}

static int visible_apps(int *out)
{
    int n = 0;
    for(int i = 0; i < CFG_APPS && i < A_N; i++) {
        const int a = CFG.order[i];
        if(a < A_N && (a == A_SET || !(CFG.hidden >> a & 1))) out[n++] = a;
    }
    return n;
}
static int mode_index(int app, int md)
{
    for(int i = 0; i < APPS_DEF[app].n; i++) if(APPS_DEF[app].modes[i] == md) return i;
    return 0;
}
static void remember(int app, int idx, uint32_t now)
{
    if(CFG.last_app != app || CFG.last_mode[app] != idx) {
        CFG.last_app = (uint8_t)app;
        CFG.last_mode[app] = (uint8_t)idx;
        cfg_mark(CFGD_MAIN, now);
    }
}

void ui_go_cfg(int page, uint32_t now)
{
    if(page < 0 || page >= CP_N) return;
    if(lvl != L_CFG) cfg_ret = lvl;
    if(cfg_pg >= 0 && cfg_pg < CP_N) cfg_cur_pg[cfg_pg] = (uint8_t)cfg_cur;
    cfg_pg = page;
    cfg_cur = cfg_cur_pg[page];
    cfg_top = 0;
    lvl = L_CFG;
    slide(1, now);
}
static void open_mode(int md, uint32_t now, bool start)
{
    if(md < 0 || md >= MD_N) return;
    const mode_def_t *m = &MODES[md];
    cur_app = m->app;
    app_cur[cur_app] = mode_index(cur_app, md);
    if(m->kind == MK_ACTION) {
        if(lvl != L_APP) { lvl = L_APP; slide(1, now); }
        if(start) mode_start(md, now);
        return;
    }
    if(m->kind == MK_CFG) { lvl = L_APP; ui_go_cfg(m->cfg_page, now); return; }
    if(m->kind == MK_ORDER) {
        lvl = L_ORDER; ord_hold = false; ord_cur = ord_top = 0;
        slide(1, now);
        return;
    }
    if(lvl != L_MODE || cur_md != md) slide(1, now);
    cur_md = md;
    lvl = L_MODE;
    remember(cur_app, app_cur[cur_app], now);
    if(start) mode_start(md, now);
}
void ui_go_mode(int md, uint32_t now) { open_mode(md, now, true); }
void ui_show_mode(int md, uint32_t now) { open_mode(md, now, false); }
void ui_go_info(int kind, int idx, uint32_t now)
{
    info_open(kind, idx);
    if(lvl != L_INFO) slide(1, now);
    lvl = L_INFO;
}
void ui_job(const char *cmd, uint32_t now)
{
    t_uijob = now ? now : 1;
    ui_run(cmd);
}
static void open_app(int a, uint32_t now)
{
    /* BUG HUNT lives on the SD card (SDK.md): its menu entry opens the app */
    if(a == A_BUG) {
        if(apps_find_native("BUGHUNT") < 0) { toast("BUGHUNT.ELF NOT ON SD", now); return; }
        ui_job("app open bughunt", now);   /* loaded already: only its screen */
        return;
    }
    cur_app = a;
    if(APPS_DEF[a].n == 1 && APPS_DEF[a].cfg == CP_NONE) { ui_go_mode(APPS_DEF[a].modes[0], now); return; }
    lvl = L_APP;
    remember(a, app_cur[a], now);
    slide(1, now);
}
static void go_desk(uint32_t now)
{
    if(lvl != L_DESK) slide(-1, now);
    lvl = L_DESK;
}
static void go_menu(uint32_t now)
{
    int vis[A_N];
    const int n = visible_apps(vis);
    for(int i = 0; i < n; i++) if(vis[i] == cur_app) menu_cur = i;
    if(lvl != L_MENU) slide(lvl == L_DESK ? 1 : -1, now);
    lvl = L_MENU;
}
void ui_back(uint32_t now)
{
    switch(lvl) {
    case L_INFO: lvl = L_MODE; break;
    case L_MODE:
        /* an SD app's screen goes back to the list it was opened from */
        if(cur_md == MD_NAPP) { cur_md = MD_NAP; slide(-1, now); return; }
        lvl = APPS_DEF[cur_app].n == 1 ? L_MENU : L_APP;
        break;
    case L_APP: go_menu(now); return;
    case L_MENU: go_desk(now); return;
    case L_CFG:
        if(cfg_pg >= 0 && cfg_pg < CP_N) cfg_cur_pg[cfg_pg] = (uint8_t)cfg_cur;
        slide(-1, now);
        cfgpage_leave(cfg_pg, now);
        cfg_mark(CFGD_MAIN, now);
        lvl = cfg_ret;
        return;
    case L_ORDER:
        ord_hold = false;
        lvl = L_APP;
        cfg_mark(CFGD_MAIN, now);
        break;
    default: return;
    }
    slide(-1, now);
}

static void stop_all(uint32_t now)
{
    if(job_current() != JOB_IDLE) { ui_run("stop"); toast("JOB STOPPED", now); }
    else if(wd_on()) { ui_run("wd off"); toast("SCANNER OFF", now); }
    else toast("NOTHING RUNNING", now);
}

enum { DESK_LAKE_WIDTH = 60 };

static void draw_desk(uint32_t now, bool quiet)
{
    clear();
    header("NODE", NODE_FW);
    const int lx1 = DESK_LAKE_WIDTH - 1, ys = 25, bed = 53;
    for(int dy = -4; dy <= 4; dy++)
        for(int dx = -4; dx <= 4; dx++) {
            const int a = dx * dx + dy * dy, b = (dx - 2) * (dx - 2) + (dy + 1) * (dy + 1);
            if(a <= 17 && b > 12) px(8 + dx, 16 + dy, true);
        }
    static const uint8_t STAR[][2] = {{22, 13}, {47, 20}, {55, 13}, {31, 21}};
    for(unsigned i = 0; i < sizeof(STAR) / sizeof(STAR[0]); i++) px(STAR[i][0], STAR[i][1], true);
    px(39, 13, true); px(38, 14, true); px(40, 14, true); px(39, 15, true);
    lake(0, lx1, ys, bed, swim);
    static const uint8_t ROCK[][3] = {{6, 4, 3}, {51, 6, 4}};
    for(unsigned i = 0; i < sizeof(ROCK) / sizeof(ROCK[0]); i++) {
        const int rx = ROCK[i][0], rw = ROCK[i][1], rh = ROCK[i][2];
        for(int dx = -rw; dx <= rw; dx++) {
            const int hh = (int)lroundf(sqrtf((float)(rw * rw - dx * dx)) * (float)rh / (float)rw);
            px(rx + dx, bed - hh, true);
        }
    }
    const int L = SHARK_L.w, span = lx1 - L;
    const int pos = (int)(swim % (unsigned)(2 * span));
    const int sx = pos < span ? pos : 2 * span - pos;
    const int dir = pos < span ? 1 : -1;
    const bool moving = !quiet && fresh(t_event, now, 450);
    shark(sx, 31, true, dir, moving ? ((now / 90) & 1 ? 1 : -1) : 0, 0);
    for(int b = 0; b < BUBBLES; b++) {
        if(!fresh(bubble_t[b], now, 1400) || quiet) continue;
        if(bubble_x[b] < 0) { bubble_x[b] = dir > 0 ? sx + L - 3 : sx + 2; bubble_y[b] = 39; }
        const float a = age01(bubble_t[b], now, 1400);
        const int by = bubble_y[b] - (int)(a * (float)(bubble_y[b] - ys - 2));
        const int bx = bubble_x[b] + (int)(sinf(a * 9.0f) * 1.5f);
        circle(bx, by, a < 0.5f ? 1 : 2, true);
        px(bx, by, false);
    }
    if(V.note[0]) {
        char n[10];
        snprintf(n, sizeof(n), "%.9s", V.note);
        const int w = small_w(n) + 6;
        card(18, 11, 18 + w, 19);
        small(21, 13, n, true);
        line(22, 20, 20, 23, true);
    }
    const int cx0 = 62, cy0 = 11, cx1 = W - 1, cy1 = 53, tx = cx0 + 11;
    card(cx0, cy0, cx1, cy1);
    int y = cy0 + 3;
    icon(cx0 + 2, y, &IC_ANT, true);
    if(link_up()) textf(tx, y, false, "P4 %d", link_rssi());
    else text(tx, y, t_link ? "P4 lost" : "P4 ...", false);
    y += 9;
    const job_kind j = job_current();
    icon(cx0 + 2, y, j == JOB_IDLE ? &IC_PAUSE : &IC_PLAY, true);
    if(j != JOB_IDLE) {
        char jn[10];
        snprintf(jn, sizeof(jn), "%.8s", job_word());
        const int e = text(tx, y, jn, false);
        (void)e;
    } else text(tx, y, V.radio_ok ? "idle" : "LR down", false);
    y += 9;
    icon(cx0 + 2, y, &IC_WIFI, true);
    if(wd_on()) textf(tx, y, false, "%u AP", V.wf_aps);
    else text(tx, y, "WD off", false);
    y += 9;
    icon(cx0 + 2, y, &IC_SAT, true);
    if(V.gps_fix) textf(tx, y, false, "%u sat", V.gps_sats);
    else if(V.gps_view) textf(tx, y, false, "%u seen", V.gps_view);
    else text(tx, y, "no fix", false);
    y += 9;
    const float pa = node_pa_c();
    if(pa == pa) smallf(cx0 + 3, y, "%dC", (int)pa);
    {
        const uint32_t up = now / 1000u;
        char u[12];
        snprintf(u, sizeof(u), "%lu:%02lu", (unsigned long)(up / 3600u), (unsigned long)(up / 60u % 60u));
        small(cx1 - 2 - small_w(u), y, u, true);
    }
    int favs[CFG_FAVS], nf = 0;
    for(int i = 0; i < CFG_FAVS; i++) if(CFG.fav[i] && CFG.fav[i] <= MD_N) favs[nf++] = CFG.fav[i] - 1;
    if(desk_cur > nf) desk_cur = nf;
    fill(0, 55, W - 1, H - 1, false);
    hline(0, W - 1, 55, true);
    const int slots = nf + 1;
    for(int i = 0; i < slots; i++) {
        const int x0 = i * W / slots, x1 = (i + 1) * W / slots - 1;
        const char *l = i == 0 ? "MENU" : MODES[favs[i - 1]].fav;
        const bool sel = i == desk_cur;
        const int lw = small_w(l), lx = x0 + (x1 - x0 + 1 - lw) / 2;
        if(sel) { fill(x0 + 1, 57, x1 - 1, H - 1, true); small(lx, 58, l, false); }
        else small(lx, 58, l, true);
        if(i) vline(x0, 57, H - 1, true);
        if(i == 0 && !sel) { hline(x0 + 2, x0 + 3, 59, true); hline(x0 + 2, x0 + 3, 61, true); }
    }
}
static void desk_key(int key, uint32_t now)
{
    const int slots = ui_fav_count() + 1;
    if(key == UI_LEFT) desk_cur = (desk_cur + slots - 1) % slots;
    else if(key == UI_RIGHT || key == UI_NEXT) desk_cur = (desk_cur + 1) % slots;
    else if(key == UI_UP || key == UI_DOWN) go_menu(now);
    else if(key == UI_CFG) ui_go_cfg(CP_DESK, now);
    else if(key == UI_OK) {
        if(!desk_cur) { go_menu(now); return; }
        int k = 0;
        for(int i = 0; i < CFG_FAVS; i++)
            if(CFG.fav[i] && CFG.fav[i] <= MD_N && ++k == desk_cur) { ui_go_mode(CFG.fav[i] - 1, now); return; }
    }
}

static void app_summary(int a, char *st, size_t sn, char *info, size_t in)
{
    st[0] = 0;
    info[0] = 0;
    char lb[20];
    const char *cmd;
    const bool busy = app_busy(a, lb, sizeof(lb), &cmd);
    switch(a) {
    case A_SUB:
        if(busy) snprintf(info, in, "%s %.3f MHZ", job_word(), (double)(job_current() == JOB_CENSUS ? V.xt_hz : job_current() == JOB_SURVEY ? V.sv_lo : V.w[0].hz) / 1e6);
        else snprintf(info, in, "%u HEARD  %u SAVED", V.sig_n, CFG_SIG_N + sub_saved_count());
        break;
    case A_MESH:
        if(busy) snprintf(info, in, "%s %u NODES %u PKTS", mesh_preset_tag(V.mesh_preset), V.mesh_n, V.mesh_pkts);
        else snprintf(info, in, "MESHTASTIC, MESHCORE");
        break;
    case A_24:
        if(busy) snprintf(info, in, "%s LISTENING", job_word());
        else snprintf(info, in, "BLE, ZIGBEE, SPECTRUM");
        break;
    case A_WD: snprintf(info, in, "%u AP  %u BLE", V.wf_aps, V.bl_devs); if(wd_on()) snprintf(st, sn, "ON"); break;
    case A_GPS:
        if(V.gps_fix) { snprintf(st, sn, "FIX"); snprintf(info, in, "%u SATS  %u WAYPOINTS", V.gps_sats, CFG_WP_N); }
        else snprintf(info, in, "%u IN VIEW, NO FIX", V.gps_view);
        break;
    case A_PAD: snprintf(info, in, "MOUSE, VOLUME, KEYS"); break;
    case A_BUG:
        if(napp_is_open("BUGHUNT")) snprintf(st, sn, "%s", napp_radio_of("BUGHUNT") ? "RUN" : "OPEN");
        snprintf(info, in, "%s", apps_find_native("BUGHUNT") >= 0 ? "TRACKERS AND BUGS" : "SD APP, NOT ON THE CARD");
        break;
    case A_DRONE: drui_row(MD_DRLIST, st, sn, info, in); break;
    case A_PAGERS: snprintf(info, in, "POCSAG 512/1200/2400"); break;
    case A_METERS: snprintf(info, in, "ITRON ERT 902-928 MHZ"); break;
    case A_APPS:
        if(apps_running() >= 0) snprintf(st, sn, "RUN");
        if(sd_mounted()) snprintf(info, in, "%d ON THE SD CARD", apps_count());
        else snprintf(info, in, "NO SD CARD");
        break;
    case A_LOG: snprintf(info, in, "%u LINES", log_total()); break;
    default: snprintf(info, in, "FAN %s  LED %s", hw_fan_name(hw_fan_mode()), hw_led_name(hw_led_mode())); break;
    }
    if(busy) snprintf(st, sn, "RUN");
}
static void draw_menu(void)
{
    int vis[A_N];
    const int n = visible_apps(vis);
    row_t r[A_N];
    memset(r, 0, sizeof(r));
    for(int i = 0; i < n; i++) {
        snprintf(r[i].label, sizeof(r[i].label), "%s", APPS_DEF[vis[i]].name);
        r[i].ic = APPS_DEF[vis[i]].ic;
        app_summary(vis[i], r[i].state, sizeof(r[i].state), r[i].info, sizeof(r[i].info));
        r[i].chevron = true;
    }
    list_draw("MENU", NULL, r, n, &menu_cur, &menu_top);
}
static void menu_key(int key, uint32_t now)
{
    int vis[A_N];
    const int n = visible_apps(vis);
    if(!n) return;
    if(key == UI_UP) menu_cur = (menu_cur + n - 1) % n;
    else if(key == UI_DOWN || key == UI_NEXT) menu_cur = (menu_cur + 1) % n;
    else if(key == UI_OK || key == UI_RIGHT) open_app(vis[menu_cur < n ? menu_cur : 0], now);
    else if(key == UI_LEFT || key == UI_BACK) go_desk(now);
    else if(key == UI_CFG && APPS_DEF[vis[menu_cur]].cfg >= 0) { cur_app = vis[menu_cur]; ui_go_cfg(APPS_DEF[cur_app].cfg, now); }
}

enum { AR_CFG = -1, AR_STOP = -2 };
static int app_rows(int a, row_t *r, int *what)
{
    int n = 0;
    for(int i = 0; i < APPS_DEF[a].n; i++) {
        const int md = APPS_DEF[a].modes[i];
        memset(&r[n], 0, sizeof(r[n]));
        snprintf(r[n].label, sizeof(r[n].label), "%s", MODES[md].name);
        r[n].ic = MODES[md].ic;
        r[n].chevron = MODES[md].kind != MK_ACTION;
        mode_row(md, r[n].state, sizeof(r[n].state), r[n].info, sizeof(r[n].info));
        what[n++] = md;
    }
    char lb[20];
    const char *cmd;
    if(app_busy(a, lb, sizeof(lb), &cmd)) {
        memset(&r[n], 0, sizeof(r[n]));
        snprintf(r[n].label, sizeof(r[n].label), "%.15s", lb);
        r[n].ic = &IC_PAUSE;
        snprintf(r[n].info, sizeof(r[n].info), "ALT HELD STOPS TOO");
        what[n++] = AR_STOP;
    }
    if(APPS_DEF[a].cfg >= 0) {
        memset(&r[n], 0, sizeof(r[n]));
        snprintf(r[n].label, sizeof(r[n].label), "CONFIG");
        r[n].ic = &IC_GEAR;
        r[n].chevron = true;
        snprintf(r[n].info, sizeof(r[n].info), "OK HELD OPENS IT TOO");
        what[n++] = AR_CFG;
    }
    return n;
}
static void draw_app(void)
{
    row_t r[12];
    int what[12];
    const int n = app_rows(cur_app, r, what);
    char lb[20];
    const char *cmd;
    list_draw(APPS_DEF[cur_app].name, app_busy(cur_app, lb, sizeof(lb), &cmd) ? "RUN" : NULL, r, n, &app_cur[cur_app], &app_top[cur_app]);
}
static void app_key(int key, uint32_t now)
{
    row_t r[12];
    int what[12];
    const int n = app_rows(cur_app, r, what);
    int *c = &app_cur[cur_app];
    if(*c >= n) *c = n - 1;
    if(key == UI_UP) *c = (*c + n - 1) % n;
    else if(key == UI_DOWN || key == UI_NEXT) *c = (*c + 1) % n;
    else if(key == UI_LEFT || key == UI_BACK) ui_back(now);
    else if(key == UI_CFG) {
        const int w = what[*c];
        const int pg = w >= 0 && MODES[w].cfg_page >= 0 ? MODES[w].cfg_page : APPS_DEF[cur_app].cfg;
        if(pg >= 0) ui_go_cfg(pg, now);
    } else if(key == UI_OK || key == UI_RIGHT) {
        const int w = what[*c];
        if(w == AR_CFG) ui_go_cfg(APPS_DEF[cur_app].cfg, now);
        else if(w == AR_STOP) {
            char lb[20];
            const char *cmd = "stop";
            app_busy(cur_app, lb, sizeof(lb), &cmd);
            ui_run(cmd);
            toast("STOPPED", now);
            (void)lb;
            if(*c > 0) (*c)--;
        } else if(w >= 0) ui_go_mode(w, now);
    }
}

/* Configuration rows belong to the OLED task. Reuse its scratch space
   for key handling and rendering to keep the task's stack shallow. */
static EXT_RAM_BSS_ATTR crow_t cfg_rows[CROWS_MAX];

static void draw_cfg(void)
{
    memset(cfg_rows, 0, sizeof(cfg_rows));
    const int n = cfgpage_rows(cfg_pg, cfg_rows);
    cfg_draw(cfgpage_title(cfg_pg), cfg_rows, n, &cfg_cur, &cfg_top);
}
static void cfg_key(int key, uint32_t now)
{
    memset(cfg_rows, 0, sizeof(cfg_rows));
    const int n = cfgpage_rows(cfg_pg, cfg_rows);
    if(!n) { if(key == UI_BACK || key == UI_LEFT) ui_back(now); return; }
    if(cfg_cur >= n) cfg_cur = n - 1;
    const crow_t *c = &cfg_rows[cfg_cur];
    if(key == UI_UP) cfg_cur = (cfg_cur + n - 1) % n;
    else if(key == UI_DOWN || key == UI_NEXT) cfg_cur = (cfg_cur + 1) % n;
    else if(key == UI_BACK || key == UI_CFG) ui_back(now);
    else if(key == UI_LEFT || key == UI_RIGHT) {
        if(c->kind == RK_VAL || c->kind == RK_DIAL || c->kind == RK_CONFIRM) cfgpage_change(cfg_pg, c->id, key == UI_RIGHT ? 1 : -1, now);
        else if(key == UI_LEFT) ui_back(now);
        else if(c->kind == RK_ACT) cfgpage_ok(cfg_pg, c->id, now);
    } else if(key == UI_OK) {
        if(c->kind == RK_VAL) cfgpage_change(cfg_pg, c->id, 1, now);
        else if(c->kind != RK_INFO) cfgpage_ok(cfg_pg, c->id, now);
    }
}

static void draw_order(void)
{
    row_t r[A_N];
    memset(r, 0, sizeof(r));
    for(int i = 0; i < A_N; i++) {
        const int a = CFG.order[i];
        snprintf(r[i].label, sizeof(r[i].label), "%s", APPS_DEF[a].name);
        r[i].ic = APPS_DEF[a].ic;
        const bool hid = a != A_SET && (CFG.hidden >> a & 1);
        snprintf(r[i].state, sizeof(r[i].state), "%s", ord_hold && i == ord_cur ? "MOVE" : hid ? "HIDE" : "SHOW");
        snprintf(r[i].info, sizeof(r[i].info), "%s", ord_hold ? "UP DOWN MOVE  OK DROP" : a == A_SET ? "ALWAYS SHOWN  OK PICK UP" : "< > SHOW/HIDE  OK PICK UP");
    }
    list_draw("MAIN MENU", ord_hold ? "MOVE" : NULL, r, A_N, &ord_cur, &ord_top);
    if(ord_hold) {
        const int y0 = 11 + (ord_cur - ord_top) * 9;
        rframe(0, y0 - 1, W - 4, y0 + 9, true);
    }
}
static void order_key(int key, uint32_t now)
{
    if(key == UI_BACK) { ui_back(now); return; }
    if(key == UI_UP || key == UI_DOWN || key == UI_NEXT) {
        const int to = key == UI_UP ? ord_cur - 1 : ord_cur + 1;
        if(to < 0 || to >= A_N) return;
        if(ord_hold) {
            const uint8_t t = CFG.order[ord_cur];
            CFG.order[ord_cur] = CFG.order[to];
            CFG.order[to] = t;
            cfg_mark(CFGD_MAIN, now);
        }
        ord_cur = to;
    } else if(key == UI_OK) ord_hold = !ord_hold;
    else if((key == UI_LEFT || key == UI_RIGHT) && !ord_hold) {
        const int a = CFG.order[ord_cur];
        if(a == A_SET) { toast("SETTINGS STAYS", now); return; }
        CFG.hidden ^= (uint16_t)(1u << a);
        cfg_mark(CFGD_MAIN, now);
    } else if(key == UI_LEFT) ord_hold = false;
}

static bool watch_frame;
static unsigned watch_notice;
static int8_t watch_notice_best;
bool ui_need_frame(uint32_t now)
{
    if(watch_frame) return true;
    if(!toast_held || toast_remaining(now)) return false;
    toast_held = false;
    return true;
}

int ui_frame(uint32_t now, bool quiet)
{
    watch_events(now);
    ui_hold_now = quiet;
    if(link_toast) {
        if(!toast_remaining(now)) toast_notice(link_up() ? "P4 LINKED" : "P4 LOST", now);
        link_toast = false;
    }
    if(watch_frame) {
        char best[12];
        snprintf(best, sizeof(best), "%d DBM", watch_notice_best);
        if(!toast_remaining(now)) toast_detail(watch_word(watch_notice), best, now);
        watch_frame = false;
    }
    if(pad_active()) {
        const int next = pad_draw(now);
        draw_toast(now, 0);
        const uint32_t left = toast_remaining(now);
        toast_held = left != 0;
        return quiet ? 1000 : left && left < (unsigned)next ? (int)left : next;
    }
    switch(lvl) {
    case L_DESK: draw_desk(now, quiet); break;
    case L_MENU: draw_menu(); break;
    case L_APP: draw_app(); break;
    case L_INFO:
        if(info_draw(now)) break;
        lvl = L_MODE;
        mode_draw(cur_md, now, quiet);
        break;
    case L_CFG: draw_cfg(); break;
    case L_ORDER: draw_order(); break;
    default: mode_draw(cur_md, now, quiet); break;
    }
    if(t_switch && !quiet && now - t_switch < SLIDE_MS) compose_slide((float)(now - t_switch) / (float)SLIDE_MS);
    else t_switch = 0;
    draw_toast(now, lvl == L_DESK ? DESK_LAKE_WIDTH : 0);
    const uint32_t left = toast_remaining(now);
    toast_held = left != 0;
    if(quiet) return 1000;
    const bool desk = lvl == L_DESK;
    bool moving = t_switch || (desk && (fresh(t_event, now, 450) || fresh(t_cmd, now, 1400))) || fresh(t_burst, now, 800) ||
                  fresh(t_ap, now, 500) || fresh(t_bl, now, 300) || fresh(t_log, now, 200) || fresh(t_pass, now, 600) ||
                  fresh(t_tag, now, 1500);
    for(int i = 0; i < WATCH_MAX; i++) moving |= fresh(t_key[i], now, 700);
    const unsigned want = lvl == L_MODE && cur_md == MD_NAPP ? napp_frame_ms() : 0;   /* an SD app that animates */
    int next = moving ? 66 : 250;
    if(left && left < (unsigned)next) next = (int)left;
    return want && (int)want < next ? (int)want : next;
}

bool ui_dismiss_toast(uint32_t now) { return toast_dismiss(now); }

void ui_key(int key, uint32_t now)
{
    if(ui_dismiss_toast(now)) return;
    if(key == UI_MENU) key = UI_CFG;
    if(key == UI_HOME) { go_desk(now); return; }
    if(key == UI_MAIN) { go_menu(now); return; }
    if(key == UI_STOP) { stop_all(now); return; }
    if(key == UI_SCREEN) { ui_run("off"); return; }
    switch(lvl) {
    case L_DESK: desk_key(key, now); break;
    case L_MENU: menu_key(key, now); break;
    case L_APP: app_key(key, now); break;
    case L_CFG: cfg_key(key, now); break;
    case L_ORDER: order_key(key, now); break;
    case L_INFO:
        if(key == UI_BACK) { if(!info_key(key, now)) ui_back(now); }
        else if(key == UI_CFG && MODES[cur_md].cfg_page >= 0) ui_go_cfg(MODES[cur_md].cfg_page, now);
        else if(!info_key(key == UI_NEXT ? UI_DOWN : key, now) && key == UI_LEFT) ui_back(now);
        break;
    default:
        /* an SD app gets every key first, BACK and MENU too */
        if(cur_md == MD_NAPP && (napp_key(key, now) || (key == UI_NEXT && napp_key(UI_DOWN, now)))) break;
        if(key == UI_BACK) ui_back(now);
        else if(key == UI_CFG && MODES[cur_md].cfg_page >= 0) ui_go_cfg(MODES[cur_md].cfg_page, now);
        else if(!mode_key(cur_md, key == UI_NEXT ? UI_DOWN : key, now) && key == UI_LEFT) ui_back(now);
        break;
    }
}

void ui_phys(int pk, uint32_t now)
{
    if(ui_dismiss_toast(now)) return;
    int f;
    switch(pk) {
    case PK_OK: f = KF_OK; break;
    case PK_SU: f = KF_UP; break;
    case PK_SD: f = KF_DOWN; break;
    case PK_SL: f = KF_LEFT; break;
    case PK_SR: f = KF_RIGHT; break;
    default: if(pk < 0 || pk >= CFG_KEYS) return; f = CFG.keymap[pk]; break;
    }
    static const int8_t K[KF_N] = {[KF_NONE] = -1, [KF_UP] = UI_UP, [KF_DOWN] = UI_DOWN, [KF_LEFT] = UI_LEFT, [KF_RIGHT] = UI_RIGHT,
                                   [KF_OK] = UI_OK, [KF_BACK] = UI_BACK, [KF_CFG] = UI_CFG, [KF_STOP] = UI_STOP,
                                   [KF_HOME] = UI_HOME, [KF_MENU] = UI_MAIN, [KF_SCREEN] = UI_SCREEN};
    if(f <= 0 || f >= KF_N || K[f] < 0) return;
    ui_key(K[f], now);
}

void ui_note(const char *msg, uint32_t now) { toast(msg, now); }

static bool mesh_is(int p, char c)
{
    const char *t = mesh_preset_tag(p);
    if(c == 'B') return t[0] == 'B';
    if(c == 'Z') return t[0] == 'Z' && t[1] >= '0' && t[1] <= '9';
    return !(t[0] == 'B' || (t[0] == 'Z' && t[1] >= '0' && t[1] <= '9'));
}

static void preview_mode(int md, uint32_t now)
{
    if(lvl != L_MODE || cur_md != md) slide(1, now);
    cur_app = MODES[md].app;
    cur_md = md;
    lvl = L_MODE;
}

bool ui_screen(const char *name, uint32_t now)
{
    /* Remote previews leave the saved last-app preference alone. */
    static const struct { const char *name; int mode; } pages[] = {
        {"pagers", MD_PGSCAN}, {"meters", MD_MSCAN}, {"wdwatch", MD_WDWATCH},
        {"wfound", MD_WFOUND}, {"wdaps", MD_APS}, {"wddevs", MD_DEVS},
        {"map", MD_MAP},
        {"maphome", MD_MAP_HOME},
        {"bursts", MD_BURSTS},
        {"drive", MD_DRIVE},
        {"bleadv", MD_BLE}, {"napp", MD_NAPP},
    };
    for(unsigned i = 0; i < sizeof(pages) / sizeof(*pages); i++) {
        if(strcmp(name, pages[i].name)) continue;
        preview_mode(pages[i].mode, now);
        return true;
    }
    if(!strcmp(name, "padmode")) return true;
    if(!strcmp(name, "device")) { ui_go_cfg(CP_DEVICE, now); return true; }
    if(!strcmp(name, "home")) { go_desk(now); return true; }
    if(!strcmp(name, "pad")) {
        if(lvl != L_CFG) { cur_app = A_PAD; lvl = L_APP; }
        return true;
    }
    if(!strcmp(name, "apps")) { ui_show_mode(MD_NAP, now); return true; }
    if(!strcmp(name, "log")) { ui_show_mode(MD_LOG, now); return true; }
    if(!strcmp(name, "gps")) { ui_show_mode(MD_POS, now); return true; }
    if(!strcmp(name, "sys")) { ui_show_mode(MD_STATUS, now); return true; }
    if(!strcmp(name, "drones")) { ui_show_mode(MD_DRLIST, now); return true; }
    if(!strcmp(name, "next") || !strcmp(name, "prev")) {
        const bool nx = name[0] == 'n';
        if(lvl == L_MODE && APPS_DEF[cur_app].n > 1) {
            const int n = APPS_DEF[cur_app].n, i = mode_index(cur_app, cur_md);
            for(int k = 1; k <= n; k++) {
                const int md = APPS_DEF[cur_app].modes[(i + (nx ? k : n - k)) % n];
                if(MODES[md].kind == MK_SCREEN) { ui_show_mode(md, now); break; }
            }
        } else if(lvl == L_DESK) go_menu(now);
        else ui_key(nx ? UI_DOWN : UI_UP, now);
        return true;
    }
    static const char *const JOBS[] = {"census", "survey", "watch", "mesh", "wd"};
    for(unsigned i = 0; i < sizeof(JOBS) / sizeof(JOBS[0]); i++) {
        if(strcmp(name, JOBS[i])) continue;
        if(fresh(t_uijob, now, 3000)) return true;
        if(lvl == L_CFG || pad_active()) return true;
        switch(i) {
        case 0: ui_show_mode(MD_READ, now); break;
        case 1: ui_show_mode(cur_md == MD_ANLZ24 ? MD_ANLZ24 : MD_ANLZ, now); break;
        case 2: ui_show_mode(cur_md == MD_SCAN ? MD_SCAN : MD_WATCH, now); break;
        case 3: preview_mode(cur_md == MD_PKTS ? MD_PKTS : cur_md == MD_LINK ? MD_LINK : cur_md == MD_BLE ? MD_BLE : cur_md == MD_ZB ? MD_ZB : MD_NODES, now); break;
        default: if(cur_md != MD_APS && cur_md != MD_DEVS) ui_show_mode(MD_DRIVE, now); break;
        }
        return true;
    }
    return false;
}

static void fix_mode(uint32_t now)
{
    if(lvl != L_MODE && lvl != L_INFO) return;
    const job_kind j = job_current();
    int want = cur_md;
    if(j == JOB_SURVEY && V.sv_hi > V.sv_lo && (cur_md == MD_ANLZ || cur_md == MD_ANLZ24))
        want = V.sv_lo >= 1000000000u ? MD_ANLZ24 : MD_ANLZ;
    else if(j == JOB_WATCH && V.w_n && (cur_md == MD_WATCH || cur_md == MD_SCAN) && !fresh(t_uijob, now, 3000))
        want = V.w_n > 1 ? MD_SCAN : cur_md;
    else if(j == JOB_MESH && V.mesh_hz && (cur_md == MD_NODES || cur_md == MD_PKTS || cur_md == MD_LINK || cur_md == MD_BLE || cur_md == MD_ZB)) {
        if(mesh_is(V.mesh_preset, 'B')) want = MD_BLE;
        else if(mesh_is(V.mesh_preset, 'Z')) want = MD_ZB;
        else if(cur_md == MD_BLE || cur_md == MD_ZB) want = MD_NODES;
    }
    if(want != cur_md && lvl == L_MODE) { cur_md = want; cur_app = MODES[want].app; app_cur[cur_app] = mode_index(cur_app, want); }
}

void ui_tick(uint32_t now, bool radio_idle)
{
    cfg_tick(now, radio_idle);
    pins_tick(now, radio_idle);
    apps_tick(now);
    drui_tick(now);
    static uint32_t last_notice;
    if(!watch_frame && (!last_notice || !fresh(last_notice, now, 1850))) {
        watch_notice = watch_take_notice(&watch_notice_best);
        if(watch_notice) { last_notice = now ? now : 1; watch_frame = true; }
    }
    napp_tick(now);
    fix_mode(now);
}

void ui_init(uint32_t now)
{
    (void)now;
    for(int a = 0; a < A_N; a++) app_cur[a] = CFG.last_mode[a] < APPS_DEF[a].n ? CFG.last_mode[a] : 0;
    oled_contrast(oled_bright_level(CFG.bright));
    int vis[A_N];
    const int n = visible_apps(vis);
    const int a = CFG.last_app;
    bool shown = false;
    for(int i = 0; i < n; i++) if(vis[i] == a) { shown = true; menu_cur = i; }
    lvl = L_DESK;
    if(CFG.boot_to == 0 && a < A_N && shown) {
        cur_app = a;
        if(APPS_DEF[a].n == 1) { cur_md = APPS_DEF[a].modes[0]; lvl = L_MODE; }
        else lvl = L_APP;
    }
    t_switch = 0;
}

void ui_splash(const char *stage, int step, int steps, uint32_t now)
{
    (void)now;
    clear();
    const float a = steps > 0 ? (float)step / (float)steps : 1.0f;
    lake(0, W - 1, 40, H - 10, (unsigned)step);
    static const char *const WORDS[2] = {"LAKE", "SHARK"};
    for(int w = 0; w < 2; w++) {
        const int x0 = 58, y0 = 5 + w * 16;
        int x = x0;
        for(const char *c = WORDS[w]; *c; c++, x += 12) {
            const uint8_t *g = font5x7 + (uint8_t)*c * 5;
            for(int cc = 0; cc < 5; cc++)
                for(int r = 0; r < 7; r++)
                    if((g[cc] >> r) & 1) fill(x + 2 * cc, y0 + 2 * r, x + 2 * cc + 1, y0 + 2 * r + 1, true);
        }
    }
    const float arc = sinf(a * 3.14159f);
    const int sx = 1 + (int)(a * 14.0f), sy = 44 - (int)(arc * 27.0f);
    shark(sx, sy, true, 1, (step & 1) ? 1 : -1, (int)((0.5f - a) * 14.0f));
    if(a > 0.08f && a < 0.5f) ripple(12, 40, 2 + step % 4, step & 1);
    if(a >= 0.5f) ripple(34, 40, 2 + step % 4, step & 1);
    fill(0, H - 9, W - 1, H - 1, false);
    hline(0, W - 1, H - 9, true);
    small(2, H - 6, stage, true);
    const int bw = 40, bx = W - bw - 2;
    rframe(bx, H - 7, bx + bw, H - 2, true);
    fill(bx + 2, H - 5, bx + 2 + (int)(a * (float)(bw - 4)), H - 4, true);
    small(W - 2 - small_w(NODE_FW) - bw - 4, H - 6, NODE_FW, true);
}
