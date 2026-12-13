#include "node_ui_int.h"
#include "node_sound.h"
#include "node_watch.h"
#include "node_napp.h"
#include "node_apps.h"
#include "node_pad.h"
#include "node_padrf.h"
#include "node_sd.h"
#include "node_pins.h"
#include "node_receive.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *cen_mod_name(unsigned m);
int keys_sens(void);
void keys_set_sens(int s);
const char *keys_sens_name(int s);

static char last_cmd[NODE_LINE_MAX];

static const struct { const char *name; uint32_t lo, hi; } SPANS[] = {
    {"433 ISM", 433050000u, 434790000u}, {"315", 314000000u, 316000000u}, {"300-350", 300000000u, 350000000u},
    {"345", 344000000u, 346000000u}, {"390", 389000000u, 391000000u}, {"868 ISM", 863000000u, 870000000u},
    {"915 ISM", 902000000u, 928000000u}, {"FRS/GMRS", 462500000u, 467800000u}, {"MARINE", 156000000u, 163000000u},
    {"AIRBAND", 118000000u, 137000000u}, {"2M", 144000000u, 148000000u}, {"70CM", 420000000u, 450000000u},
    {"FREQ+-1M", 0, 1000000u}, {"FREQ+-5M", 0, 5000000u},
};
#define N_SPANS (int)(sizeof(SPANS) / sizeof(SPANS[0]))
static const struct { const char *name; uint32_t lo, hi; } SPANS24[] = {
    {"WIFI", 2400000000u, 2484000000u}, {"FULL", 2400000000u, 2500000000u}, {"WIFI 1", 2401000000u, 2423000000u},
    {"WIFI 6", 2426000000u, 2448000000u}, {"WIFI 11", 2451000000u, 2473000000u},
};
#define N_SPANS24 (int)(sizeof(SPANS24) / sizeof(SPANS24[0]))
static const float WIN[] = {0, 12.5f, 25, 50, 100, 125};
static const uint8_t GAIN[] = {0, 6, 8, 10, 11, 12, 13};
static const uint16_t RATE[] = {500, 250, 125};
static const uint8_t TRACK_S[] = {0, 5, 30, 60};

uint32_t sub_span_lo(int i)
{
    if(i < 0 || i >= N_SPANS) i = 0;
    if(SPANS[i].lo) return SPANS[i].lo;
    const uint32_t d = SPANS[i].hi, f = CFG.sub_hz;
    return f > d + 150000000u ? f - d : 150000000u;
}
uint32_t sub_span_hi(int i)
{
    if(i < 0 || i >= N_SPANS) i = 0;
    if(SPANS[i].lo) return SPANS[i].hi;
    return CFG.sub_hz + SPANS[i].hi;
}

bool utc_now(uint32_t *day, uint32_t *s)
{
    int y, mo, d, h, mi, se;
    if(!V.date[0] || !V.utc[0]) return false;
    if(sscanf(V.date, "%d-%d-%d", &y, &mo, &d) != 3 || sscanf(V.utc, "%d:%d:%d", &h, &mi, &se) != 3) return false;
    *day = (uint32_t)(y * 10000 + mo * 100 + d);
    *s = (uint32_t)(h * 3600 + mi * 60 + se);
    return true;
}
static const char *stamp(void)
{
    static char b[24];
    snprintf(b, sizeof(b), "%s,%s", V.date, V.utc);
    return b;
}
static double e6(int32_t v) { return (double)v / 1e6; }
static bool mesh_kind(int p, char c)
{
    const char *t = mesh_preset_tag(p);
    const bool b = t[0] == 'B', z = t[0] == 'Z' && t[1] >= '0' && t[1] <= '9';
    return c == 'B' ? b : c == 'Z' ? z : !(b || z);
}
static uint32_t job_hz(void)
{
    switch(job_current()) {
    case JOB_CENSUS: return V.xt_hz;
    case JOB_SURVEY: return V.sv_lo;
    case JOB_WATCH: return V.w_n ? V.w[0].hz : 0;
    case JOB_MESH: return V.mesh_hz;
    default: return 0;
    }
}
static bool job_24(void) { return job_hz() >= 1000000000u; }

int app_busy(int app, char *label, size_t n, const char **cmd)
{
    const job_kind j = job_current();
    *cmd = "stop";
    bool b = false;
    switch(app) {
    case A_SUB: b = j == JOB_REPLAY || ((j == JOB_CENSUS || j == JOB_SURVEY || j == JOB_WATCH) && !job_24()); break;
    case A_PAGERS: b = j == JOB_PAGERS; break;
    case A_METERS: b = j == JOB_METERS; break;
    case A_MESH: b = j == JOB_MESH && mesh_kind(V.mesh_preset, 'L'); break;
    case A_24: b = (j == JOB_MESH && !mesh_kind(V.mesh_preset, 'L')) || ((j == JOB_SURVEY || j == JOB_CENSUS) && job_24()); break;
    case A_WD:
        if(wd_on()) { snprintf(label, n, "%s", watch_running() ? "STOP WATCH" : "STOP DRIVE"); *cmd = "wd off"; return 1; }
        return 0;
    case A_APPS:
        if(apps_running() >= 0 || j == JOB_APP) { snprintf(label, n, "STOP %.10s", j == JOB_APP && napp_radio_name() ? napp_radio_name() : "APP"); *cmd = "app stop"; return 1; }
        return 0;
    case A_BUG:
        if(j != JOB_APP || !napp_radio_of("BUGHUNT")) return 0;
        snprintf(label, n, "STOP BUG HUNT");
        *cmd = "app stop";
        return 1;
    case A_DRONE:
        if(!drones_on()) return 0;
        snprintf(label, n, "STOP LISTEN");
        *cmd = "drones off";
        return 1;
    default: return 0;
    }
    if(b) snprintf(label, n, "STOP %s", job_word());
    return b;
}

static void cmd_read(char *c, size_t n, uint32_t hz)
{
    const int g = GAIN[CFG.sub_gain % sizeof(GAIN)];
    char gs[8] = "";
    if(g) snprintf(gs, sizeof(gs), " g=%d", g);
    snprintf(c, n, "census %.4f ksps=%u thr=%u%s", hz / 1e6, RATE[CFG.sub_rate % 3], CFG.sub_thr, gs);
}
static void cmd_survey(char *c, size_t n, uint32_t lo, uint32_t hi)
{
    const int g = GAIN[CFG.sub_gain % sizeof(GAIN)];
    char gs[8] = "";
    if(g && lo < 1000000000u) snprintf(gs, sizeof(gs), " g=%d", g);
    snprintf(c, n, "survey %.3f %.3f k=%u%s", lo / 1e6, hi / 1e6, RATE[CFG.sub_rate % 3], gs);
}
static void cmd_watch(char *c, size_t n, const uint32_t *hz, int k)
{
    int o = snprintf(c, n, "watch ");
    for(int i = 0; i < k && o < (int)n; i++) o += snprintf(c + o, n - (size_t)o, "%s%.4f", i ? "," : "", hz[i] / 1e6);
    if(o < (int)n) o += snprintf(c + o, n - (size_t)o, " thr=%u", CFG.sub_wthr);
    const float w = WIN[CFG.sub_win % 6];
    if(w > 0 && o < (int)n) o += snprintf(c + o, n - (size_t)o, " bw=%g", (double)w);
    const int g = GAIN[CFG.sub_gain % sizeof(GAIN)];
    if(g && o < (int)n) snprintf(c + o, n - (size_t)o, " g=%d", g);
}
static int scan_list(uint32_t *hz)
{
    int k = 0;
    for(int i = 0; i < CFG_SCAN; i++) if(CFG.scan_hz[i]) hz[k++] = CFG.scan_hz[i];
    return k;
}
static int mesh_p(void)
{
    int p = CFG.mesh_preset;
    if(p >= mesh_presets() || !mesh_kind(p, 'L')) p = 0;
    return p;
}
static uint32_t zb_hz(void) { return 2405000000u + 5000000u * (CFG.zb_ch % 16); }

static const char *const PAGER_BAUD[] = {"auto", "512", "1200", "2400"};
static const char *const PAGER_POL[] = {"auto", "normal", "invert"};

static bool build_cmd(int md, char *c, size_t n)
{
    uint32_t hz[CFG_SCAN];
    switch(md) {
    case MD_READ: case MD_BURSTS: cmd_read(c, n, CFG.sub_hz); return true;
    case MD_ANLZ: cmd_survey(c, n, sub_span_lo(CFG.sub_span), sub_span_hi(CFG.sub_span)); return true;
    case MD_WATCH: cmd_watch(c, n, &CFG.sub_hz, 1); return true;
    case MD_SCAN: { const int k = scan_list(hz); if(!k) return false; cmd_watch(c, n, hz, k); return true; }
    case MD_PAGERS: case MD_PGSCAN: {
        char plan[5 + PAGER_SCAN_N * 11 + 1] = "";
        if(CFG.pager_plan == PAGER_VHF) {
            snprintf(plan, sizeof(plan), "%s%.6f", md == MD_PGSCAN ? "list:" : "", PAGER_VHF_HZ / 1e6);
        } else if(CFG.pager_plan == PAGER_LIST || (md == MD_PGSCAN && CFG.pager_plan == PAGER_US_LIST)) {
            const bool us = CFG.pager_plan == PAGER_US_LIST;
            if(md == MD_PGSCAN) snprintf(plan, sizeof(plan), "%s", us ? "scan" : "list:");
            unsigned k = strlen(plan);
            unsigned added = 0;
            for(int i = 0; i < PAGER_SCAN_N; i++) if(pager_hz_ok(CFG.pager_hz[i])) {
                k += snprintf(plan + k, sizeof(plan) - k, "%s%.6f", us || added ? "," : "", CFG.pager_hz[i] / 1e6);
                added++;
                if(md == MD_PAGERS) break;
            }
            if(!us && !added) return false;
        } else if(md == MD_PAGERS) snprintf(plan, sizeof(plan), "%.6f", pager_us_hz[0] / 1e6);
        else snprintf(plan, sizeof(plan), "scan");
        snprintf(c, n, "pagers %s %s %s", plan, PAGER_BAUD[CFG.pager_rate % 4], PAGER_POL[CFG.pager_polarity % 3]);
        return true;
    }
    case MD_MSCAN: snprintf(c, n, "meters scan"); return true;
    case MD_METERS:
        if(CFG.meter_band == METER_HOP) snprintf(c, n, "meters scan");
        else snprintf(c, n, "meters %.6f", CFG.meter_hz / 1e6);
        return true;
    case MD_NODES: case MD_PKTS: case MD_LINK: {
        const int p = mesh_p();
        if(CFG.mesh_hz) snprintf(c, n, "mesh %s %.4f", mesh_preset_tag(p), CFG.mesh_hz / 1e6);
        else snprintf(c, n, "mesh %s", mesh_preset_tag(p));
        return true;
    }
    case MD_BLE: snprintf(c, n, "mesh B%d", 37 + CFG.ble_ch % 3); return true;
    case MD_ZB: snprintf(c, n, "mesh Z11 %.0f", zb_hz() / 1e6); return true;
    case MD_ANLZ24: { const int s = CFG.s24_span % N_SPANS24; cmd_survey(c, n, SPANS24[s].lo, SPANS24[s].hi); return true; }
    default: return false;
    }
}
static bool running_as(int md)
{
    const job_kind j = job_current();
    switch(md) {
    case MD_PAGERS: case MD_PGSCAN: return j == JOB_PAGERS && receive_tune(false).scan == (md == MD_PGSCAN);
    case MD_METERS: case MD_MSCAN: return j == JOB_METERS && receive_tune(true).scan == (md == MD_MSCAN || CFG.meter_band == METER_HOP);
    case MD_READ: case MD_BURSTS: return j == JOB_CENSUS && V.xt_hz == CFG.sub_hz;
    case MD_ANLZ: return j == JOB_SURVEY && V.sv_lo == sub_span_lo(CFG.sub_span) && V.sv_hi == sub_span_hi(CFG.sub_span);
    case MD_WATCH: return j == JOB_WATCH && V.w_n == 1 && V.w[0].hz == CFG.sub_hz;
    case MD_SCAN: {
        uint32_t hz[CFG_SCAN];
        const int k = scan_list(hz);
        if(j != JOB_WATCH || (int)V.w_n != k) return false;
        for(int i = 0; i < k; i++) if(V.w[i].hz != hz[i]) return false;
        return true;
    }
    case MD_LINK: return j == JOB_MESH && V.mesh_lora;
    case MD_NODES: case MD_PKTS: return j == JOB_MESH && V.mesh_preset == mesh_p() && (!CFG.mesh_hz || V.mesh_hz == CFG.mesh_hz);
    case MD_BLE: return j == JOB_MESH && mesh_kind(V.mesh_preset, 'B') && mesh_preset_tag(V.mesh_preset)[2] == (char)('7' + CFG.ble_ch % 3);
    case MD_ZB: return j == JOB_MESH && mesh_kind(V.mesh_preset, 'Z') && V.mesh_hz == zb_hz();
    case MD_ANLZ24: { const int s = CFG.s24_span % N_SPANS24; return j == JOB_SURVEY && V.sv_lo == SPANS24[s].lo && V.sv_hi == SPANS24[s].hi; }
    default: return false;
    }
}
static void start_cmd(const char *c, uint32_t now)
{
    if(cfg_dirty()) {
        if(job_current() != JOB_IDLE) ui_run("stop");
        ui_run("uisave");
    }
    snprintf(last_cmd, sizeof(last_cmd), "%s", c);
    ui_job(c, now);
}
static void mode_apply(int md, uint32_t now)
{
    char c[NODE_LINE_MAX];
    if(!build_cmd(md, c, sizeof(c)) || !strcmp(c, last_cmd)) return;
    if(job_current() != JOB_IDLE) ui_run("stop");
    if(cfg_dirty()) ui_run("uisave");
    snprintf(last_cmd, sizeof(last_cmd), "%s", c);
    ui_job(c, now);
    toast("APPLIED", now);
}

static void mark_at(const char *name, int32_t lat, int32_t lon, uint32_t now)
{
    cfg_wpt_t w;
    memset(&w, 0, sizeof(w));
    w.lat = lat; w.lon = lon;
    utc_now(&w.utc_day, &w.utc_s);
    if(name && name[0]) snprintf(w.name, sizeof(w.name), "%.11s", name);
    else {
        unsigned hi = 0;
        for(unsigned i = 0; i < CFG_WP_N; i++) {
            unsigned k;
            if(sscanf(CFG_WP[i].name, "WP%u", &k) == 1 && k > hi) hi = k;
        }
        snprintf(w.name, sizeof(w.name), "WP%02u", (hi + 1) % 100);
    }
    const bool full = CFG_WP_N >= CFG_WPT;
    cfg_wpt_add(&w);
    cfg_mark(CFGD_WPT, now);
    char l[96];
    snprintf(l, sizeof(l), "%s,%s,%.6f,%.6f", stamp(), w.name, e6(lat), e6(lon));
    sd_put(SDF_WPT, l);
    ui_emit("UI mark %s %.6f %.6f", w.name, e6(lat), e6(lon));
    char t[24];
    snprintf(t, sizeof(t), full ? "%s (OLDEST GONE)" : "MARKED %s", w.name);
    toast(t, now);
}
static void mark_here(uint32_t now)
{
    if(!V.gps_fix) { toast("NO GPS FIX", now); return; }
    mark_at(NULL, (int32_t)lround(V.lat * 1e6), (int32_t)lround(V.lon * 1e6), now);
}

static int sig_sorted(int *o)
{
    int n = 0;
    const unsigned k = V.sig_n < SIG_MAX ? V.sig_n : SIG_MAX;
    for(unsigned i = 0; i < k; i++) if(V.sig[i].n) o[n++] = (int)i;
    for(int i = 1; i < n; i++)
        for(int j = i; j > 0 && V.sig[o[j]].last_ms > V.sig[o[j - 1]].last_ms; j--) { const int t = o[j]; o[j] = o[j - 1]; o[j - 1] = t; }
    return n;
}
static int mesh_sorted(int *o, int sort)
{
    const int n = (int)(V.mesh_n < MESH_MAX ? V.mesh_n : MESH_MAX);
    for(int i = 0; i < n; i++) o[i] = i;
    for(int i = 1; i < n; i++)
        for(int j = i; j > 0; j--) {
            const int a = o[j], b = o[j - 1];
            bool sw;
            if(sort == 1) sw = V.mesh[a].rssi > V.mesh[b].rssi;
            else if(sort == 2) sw = strcmp(V.mesh[a].name, V.mesh[b].name) < 0;
            else sw = V.mesh[a].last_ms > V.mesh[b].last_ms;
            if(!sw) break;
            o[j] = b; o[j - 1] = a;
        }
    return n;
}
static int wd_sorted(const wd_item_t *t, unsigned cnt, int *o, int sort, int filter)
{
    int n = 0;
    const unsigned k = cnt < WD_LIST ? cnt : WD_LIST;
    for(unsigned i = 0; i < k; i++) {
        if(filter == 1 && nc_category(t[i].kind) != NC_TRACKER) continue;
        if(filter == 2 && !t[i].name[0]) continue;
        o[n++] = (int)i;
    }
    for(int i = 1; i < n; i++)
        for(int j = i; j > 0; j--) {
            const wd_item_t *a = &t[o[j]], *b = &t[o[j - 1]];
            bool sw;
            if(sort == 1) sw = a->first_s > b->first_s;
            else if(sort == 2) sw = a->last_s < b->last_s;
            else sw = a->rssi > b->rssi;
            if(!sw) break;
            const int x = o[j]; o[j] = o[j - 1]; o[j - 1] = x;
        }
    return n;
}
static uint32_t now_s(uint32_t now) { return now / 1000u; }

void mode_row(int md, char *st, size_t sn, char *in, size_t inn)
{
    st[0] = in[0] = 0;
    const bool run = running_as(md);
    if(run) snprintf(st, sn, "RUN");
    uint32_t hz[CFG_SCAN];
    switch(md) {
    case MD_PGSCAN: snprintf(in, inn, "%s  %u KEPT", pager_plan_label(), receive_pages()); break;
    case MD_PAGERS: snprintf(in, inn, "ONE CHANNEL"); break;
    case MD_MSCAN: snprintf(in, inn, "910-920 MHZ"); break;
    case MD_METERS: snprintf(in, inn, "SCM, SCM+, IDM"); break;
    case MD_READ: snprintf(in, inn, "%.3f THR %u  %u HEARD", CFG.sub_hz / 1e6, CFG.sub_thr, V.sig_n); break;
    case MD_BURSTS: snprintf(in, inn, "%u BURSTS AT %.3f", V.xt_bursts, CFG.sub_hz / 1e6); break;
    case MD_MAP: snprintf(in, inn, "ROADS, TRACK AND FINDINGS"); break;
    case MD_MAP_HOME: snprintf(in, inn, "MAP FALLBACK POSITION"); break;
    case MD_ANLZ: snprintf(in, inn, "%s  %.2f-%.2f", SPANS[CFG.sub_span % N_SPANS].name, sub_span_lo(CFG.sub_span) / 1e6, sub_span_hi(CFG.sub_span) / 1e6); break;
    case MD_WATCH: snprintf(in, inn, "%.3f KEY-UPS, THR %u", CFG.sub_hz / 1e6, CFG.sub_wthr); break;
    case MD_SCAN: snprintf(in, inn, "%d CHANNELS  LOCK %s", scan_list(hz), CFG.sub_lock ? "ON" : "OFF"); break;
    case MD_SAVED: if(!run) snprintf(st, sn, "%u", CFG_SIG_N + sub_saved_count()); snprintf(in, inn, "SIGNALS YOU KEPT"); break;
    case MD_NODES: snprintf(in, inn, "%s  %u NODES", upper(mesh_preset_name(mesh_p())), job_current() == JOB_MESH ? V.mesh_n : 0); break;
    case MD_PKTS: snprintf(in, inn, "%u OK  %u BAD", V.mesh_pkts, V.mesh_bad); break;
    case MD_LINK: snprintf(in, inn, "TX %s  %u FORWARDED", V.mtx_latch ? "HOT" : V.mtx_armed ? "ARMED" : "SAFE", V.mfwd); break;
    case MD_BLE: snprintf(in, inn, "ADVERTS ON CH %d", 37 + CFG.ble_ch % 3); break;
    case MD_ZB: snprintf(in, inn, "CH %d  %.0f MHZ", 11 + CFG.zb_ch % 16, zb_hz() / 1e6); break;
    case MD_ANLZ24: snprintf(in, inn, "%s  %.0f-%.0f", SPANS24[CFG.s24_span % N_SPANS24].name, SPANS24[CFG.s24_span % N_SPANS24].lo / 1e6, SPANS24[CFG.s24_span % N_SPANS24].hi / 1e6); break;
    case MD_DRIVE: if(wd_on()) snprintf(st, sn, "ON"); snprintf(in, inn, "%u AP  %u BLE  %u TAGS", V.wf_aps, V.bl_devs, V.tags); break;
    case MD_APS: snprintf(st, sn, "%u", V.ap_n); snprintf(in, inn, "NEAREST FIRST, OK DETAILS"); break;
    case MD_WDWATCH:
        if(watch_running()) snprintf(st, sn, "ON");
        snprintf(in, inn, "WIFI + BLE CATEGORY ALERTS");
        break;
    case MD_WFOUND: snprintf(in, inn, "WATCH FINDINGS"); break;
    case MD_DEVS: snprintf(st, sn, "%u", V.dev_n); snprintf(in, inn, "TRACKERS, NEW, GONE"); break;
    case MD_POS:
        if(V.gps_fix) { snprintf(st, sn, "FIX"); snprintf(in, inn, "%.4f %.4f", V.lat, V.lon); }
        else snprintf(in, inn, "%u IN VIEW, NO FIX YET", V.gps_view);
        break;
    case MD_WPTS: snprintf(st, sn, "%u", CFG_WP_N); snprintf(in, inn, "DISTANCE AND BEARING"); break;
    case MD_MARK: snprintf(in, inn, V.gps_fix ? "SAVE THIS SPOT NOW" : "NEEDS A GPS FIX"); break;
    case MD_MOUSE: if(PAD.mode == PAD_MOUSE) snprintf(st, sn, "ON"); snprintf(in, inn, "STICK MOVES THE PC"); break;
    case MD_VOL: snprintf(in, inn, "STICK TURNS THE KNOB"); break;
    case MD_KEYS: if(PAD.mode == PAD_KEYS) snprintf(st, sn, "ON"); snprintf(in, inn, "ARROWS, PLAY, VOLUME"); break;
    case MD_TUNE: snprintf(in, inn, "DIAL A FREQUENCY"); break;
    case MD_STATUS: snprintf(in, inn, "BATTERY, PA, FAN, MEMORY"); break;
    case MD_POWER: {
        const float v = node_battery_v();
        if(v == v && v > 5.5f) snprintf(in, inn, "%.2fV  RUNTIME", (double)v);
        else snprintf(in, inn, "USB, NO PACK");
        break;
    }
    case MD_STORAGE: snprintf(in, inn, sd_mounted() ? "CARD, FILES, SESSION" : "NO SD CARD"); break;
    case MD_DEVICE: snprintf(in, inn, "BRIGHTNESS LED FAN STICK"); break;
    case MD_DESK: snprintf(in, inn, "SHORTCUTS ON THE DESKTOP"); break;
    case MD_ORDER: snprintf(in, inn, "SHOW, HIDE, REORDER"); break;
    case MD_KEYMAP: snprintf(in, inn, "WHAT EACH BUTTON DOES"); break;
    case MD_PINS: {
        int k = 0;
        for(int r = 0; r < PR_N; r++) k += pins_get(r) >= 0;
        snprintf(in, inn, "%d OF %d ROLES ON P5", k, PR_N);
        break;
    }
    case MD_DRLIST: case MD_DRRADAR: st[0] = 0; drui_row(md, st, sn, in, inn); break;
    default: break;
    }
}

int mode_start(int md, uint32_t now)
{
    char c[NODE_LINE_MAX];
    switch(md) {
    case MD_DRIVE: case MD_APS: case MD_DEVS:
        if(!wd_on()) ui_job("wd on", now);
        return 0;
    case MD_WDWATCH:
        if(!watch_running()) ui_job("wd watch", now);
        return 0;
    case MD_SAVED: ui_run("sub refresh"); return 0;
    case MD_MARK: mark_here(now); return 0;
    case MD_MOUSE: ui_run("pad mouse"); return 0;
    case MD_VOL: ui_run("pad dial PCVOL"); return 0;
    case MD_KEYS: ui_run("pad keys"); return 0;
    case MD_TUNE: pad_dial_put(PAD_FREQ, CFG.sub_hz / 1e6); ui_run("pad dial FREQ"); return 0;
    case MD_DRLIST: case MD_DRRADAR: return drui_start(md, now);
    default: break;
    }
    if((md == MD_SCAN || md == MD_PAGERS || md == MD_PGSCAN) && !build_cmd(md, c, sizeof(c))) { toast("SCAN LIST EMPTY", now); return 0; }
    if(!build_cmd(md, c, sizeof(c)) || running_as(md)) return 0;
    start_cmd(c, now);
    return 1;
}
bool mode_running(int md)
{
    if(md == MD_DRLIST || md == MD_DRRADAR) return drui_running(md);
    return md == MD_WDWATCH ? watch_running() : running_as(md);
}

static void empty_card(const char *what, const char *how)
{
    card(4, 16, W - 6, 50);
    text(10, 22, what, false);
    small(10, 37, how, true);
}

#define FISH 8
typedef struct { float off, db, adb, dur, t_new, t_old; int count; bool newest; } fish_t;
static bool fish_lock;
static float fish_off;
static int shark_x, shark_tx;
static int census_fish(fish_t *f, float *span_out)
{
    const unsigned n = V.xt_head < XT_KEEP ? V.xt_head : XT_KEEP;
    int nf = 0;
    float span = 5000.0f;
    for(unsigned i = 0; i < n; i++) {
        const unsigned k = (V.xt_head - 1 - i) % XT_KEEP;
        const float off = V.xt[k].off, db = V.xt[k].db - V.xt_floor;
        if(fabsf(off) > span) span = fabsf(off);
        int j = 0;
        for(; j < nf; j++) if(fabsf(f[j].off - off) < 1500.0f) break;
        if(j == nf) {
            if(nf == FISH) continue;
            f[nf] = (fish_t){off, db, V.xt[k].db, V.xt[k].dur, V.xt[k].t, V.xt[k].t, 0, i == 0};
            nf++;
        }
        f[j].count++;
        f[j].t_old = V.xt[k].t;
    }
    if(span_out) *span_out = span;
    return nf;
}
static int fish_cur(const fish_t *f, int nf)
{
    if(fish_lock) {
        for(int j = 0; j < nf; j++) if(fabsf(f[j].off - fish_off) < 1500.0f) return j;
        fish_lock = false;
    }
    for(int j = 0; j < nf; j++) if(f[j].newest) return j;
    return 0;
}

static int rd_sel, rd_top;
static bool rd_lake;
static void draw_lake(uint32_t now, bool quiet)
{
    char t[32];
    fish_t f[FISH];
    float span;
    const int nf = census_fish(f, &span);
    const int cur = nf ? fish_cur(f, nf) : -1;
    span = span * 1.15f + 500.0f;
    const int ys = 22, y1 = 55;
    lake(0, W - 1, ys, y1, V.xt_bursts);
    vline(W / 2, ys - 4, ys - 1, true);
    px(W / 2 - 1, ys - 4, true); px(W / 2 + 1, ys - 4, true);
    smallf(0, 13, "-%dK", (int)(span / 1000.0f + 0.5f));
    smallf(W - 1 - small_w("+00K"), 13, "+%dK", (int)(span / 1000.0f + 0.5f));
    const float ja = quiet ? 1.0f : age01(t_burst, now, 800);
    int newest_x = W / 2;
    for(int j = nf - 1; j >= 0; j--) {
        const int x = W / 2 + (int)(f[j].off / span * (float)(W / 2 - 6));
        const float db = f[j].db < 0 ? 0 : f[j].db > 40 ? 40 : f[j].db;
        int y = y1 - 3 - (int)(db / 40.0f * (float)(y1 - ys - 8));
        const int size = f[j].count >= 8 ? 2 : f[j].count >= 3 ? 1 : 0;
        if(f[j].newest && ja < 1.0f) {
            const float arc = sinf(ja * 3.14159f);
            y = (int)((float)y - arc * (float)(y - ys + 8));
            ripple(x, ys, 2 + (int)(ja * 6.0f), ja > 0.5f);
        }
        fish(x, y, size, f[j].off >= 0 ? 1 : -1, false);
        if(j == cur) {
            newest_x = x;
            const int rx = FISHES[size].w / 2 + 3, ry = FISHES[size].h / 2 + 3;
            for(int sxn = -1; sxn <= 1; sxn += 2)
                for(int syn = -1; syn <= 1; syn += 2) {
                    const int cx = x + sxn * rx, cy = y + syn * ry;
                    px(cx, cy, true); px(cx - sxn, cy, true); px(cx, cy - syn, true);
                }
        }
    }
    shark_tx = newest_x - SHARK_S.w / 2;
    if(quiet) shark_x = shark_tx;
    else if(shark_x != shark_tx) shark_x += (shark_tx - shark_x) / 3 + (shark_tx > shark_x ? 1 : -1);
    shark(shark_x, y1 - 7, false, shark_tx >= shark_x ? 1 : -1, (!quiet && shark_x != shark_tx) ? ((now / 90) & 1 ? 1 : -1) : 0, 0);
    if(nf && cur >= 0) {
        const double mhz = ((double)V.xt_hz + f[cur].off) / 1e6;
        if(f[cur].count >= 3) snprintf(t, sizeof(t), "%.4f EVERY %.1fS", mhz, (double)((f[cur].t_new - f[cur].t_old) / (float)(f[cur].count - 1)));
        else snprintf(t, sizeof(t), "%.4f %dX %.0fMS", mhz, f[cur].count, (double)f[cur].dur);
    } else snprintf(t, sizeof(t), "%u BURSTS", V.xt_bursts);
    strip(t, fish_lock ? "LOCK" : "< LIST");
}
static const char *mod_up(int m) { return upper(cen_mod_name((unsigned)m)); }
static void draw_bursts(void)
{
    clear();
    char mhz[14];
    snprintf(mhz, sizeof(mhz), "%.3f", (V.xt_hz ? V.xt_hz : CFG.sub_hz) / 1e6);
    header("BURSTS", mhz);
    const unsigned head = V.xt_head;
    const bool run = job_current() == JOB_CENSUS;
    if(!head) {
        empty_note("NO BURSTS HEARD", run ? "LISTENING" : "OK STARTS RECEIVER");
        hints("BACK", run ? NULL : "START", "READ");
        return;
    }
    const unsigned n = head < XT_KEEP ? head : XT_KEEP;
    const typeof(V.xt[0]) last = V.xt[(head - 1) % XT_KEEP];
    const float latest = last.t + last.dur / 1000.0f;
    smallf(3, 11, "%u BURSTS", V.xt_bursts);
    small(W - 3 - small_w("DB OVER FLOOR"), 11, "DB OVER FLOOR", true);
    hline(4, 123, 45, true);
    vline(4, 45, 48, true);
    vline(64, 45, 48, true);
    vline(123, 45, 48, true);
    for(unsigned i = 0; i < n; i++) {
        const typeof(V.xt[0]) b = V.xt[(head - 1 - i) % XT_KEEP];
        const float age = latest - b.t;
        const float end_age = age - b.dur / 1000.0f;
        if(!isfinite(age) || !isfinite(end_age) || end_age > 8.0f || age < 0) continue;
        const int start = 123 - (int)(fminf(8, age) * (119.0f / 8));
        const int end = 123 - (int)(fmaxf(0, end_age) * (119.0f / 8));
        const int h = (int)fminf(26, fmaxf(1, b.over_floor));
        vline(end, 45 - h, 44, true);
        hline(start, end, 45 - h, true);
    }
    small(3, 49, "-8S", true);
    small(56, 49, "-4S", true);
    small(101, 49, "LATEST", true);
    hints("BACK", run ? NULL : "START", "READ");
}

static void draw_read(uint32_t now, bool quiet)
{
    clear();
    char t[40], b[16];
    const bool run = job_current() == JOB_CENSUS;
    const uint32_t f = V.xt_hz ? V.xt_hz : CFG.sub_hz;
    snprintf(b, sizeof(b), "%.3f", f / 1e6);
    header(rd_lake ? "LAKE" : "READ", b);
    if(rd_lake) { draw_lake(now, quiet); return; }
    int o[SIG_MAX];
    const int n = sig_sorted(o);
    if(!n) {
        text(3, 13, run ? "listening on" : "radio stopped", false);
        snprintf(t, sizeof(t), "%.3f", f / 1e6);
        const int e = big(3, 24, t, NULL, 1.0f);
        small(e + 3, 26, "MHZ", true);
        if(run) smallf(e + 3, 33, "%uK", V.xt_rate ? V.xt_rate / 1000u : RATE[CFG.sub_rate % 3]);
        const int g = GAIN[CFG.sub_gain % sizeof(GAIN)];
        if(g) snprintf(t, sizeof(t), "THR %u DB  GAIN %d", CFG.sub_thr, g);
        else snprintf(t, sizeof(t), "THR %u DB  GAIN AUTO", CFG.sub_thr);
        strip(t, run ? "OK CONFIG" : "OK START");
        return;
    }
    const int rows = 3;
    if(rd_sel >= n) rd_sel = n - 1;
    if(rd_sel < rd_top) rd_top = rd_sel;
    if(rd_sel >= rd_top + rows) rd_top = rd_sel - rows + 1;
    for(int r = 0; r < rows && rd_top + r < n; r++) {
        const int i = o[rd_top + r], y = 11 + r * 15;
        const typeof(V.sig[0]) *g = &V.sig[i];
        const bool sel = rd_top + r == rd_sel;
        if(sel) fill(0, y, W - 1, y + 14, true);
        else if(now - g->last_ms < 1500u) vline(0, y + 3, y + 8, true);
        const char *proto = g->raw.proto[0] ? g->raw.proto : mod_up(g->mod);
        if(sel) text_dark(3, y + 1, proto); else text(3, y + 1, proto, false);
        snprintf(t, sizeof(t), "%.3f", g->hz / 1e6);
        small(W - 3 - small_w(t), y + 2, t, !sel);
        if(g->raw.value[0]) snprintf(t, sizeof(t), "%s", g->raw.value);
        else {
            const uint32_t baud = g->raw.n ? g->raw.baud : g->baud;
            if(baud && g->raw.n) {
                if(baud >= 1000) snprintf(t, sizeof(t), "%.1f kBd  %ue", baud / 1000.0, g->raw.n);
                else snprintf(t, sizeof(t), "%lu Bd  %ue", (unsigned long)baud, g->raw.n);
            } else if(g->raw.min_us) {
                snprintf(t, sizeof(t), "%luus MIN  %ue", (unsigned long)g->raw.min_us, g->raw.n);
            } else if(g->raw.n) snprintf(t, sizeof(t), "%u EDGES", g->raw.n);
            else if(baud) snprintf(t, sizeof(t), "%lu Bd", (unsigned long)baud);
            else t[0] = 0;
        }
        small(3, y + 9, t, !sel);
        if(!g->raw.value[0]) {
            snprintf(t, sizeof(t), "%d DBFS", g->db);
            small(W - 3 - small_w(t), y + 9, t, !sel);
        }
    }
    const int i = o[rd_sel];
    snprintf(t, sizeof(t), "X%u  %d DBFS", V.sig[i].n, V.sig[i].db);
    strip(t, "OK INFO");
}
static bool key_read(int key, uint32_t now)
{
    if(rd_lake) {
        if(key == UI_LEFT || key == UI_RIGHT) { rd_lake = false; return true; }
        fish_t f[FISH];
        const int nf = census_fish(f, NULL);
        if(!nf) return true;
        const int cur = fish_cur(f, nf);
        if(key == UI_UP || key == UI_DOWN) {
            fish_lock = true;
            fish_off = f[key == UI_UP ? (cur + nf - 1) % nf : (cur + 1) % nf].off;
            return true;
        }
        if(key == UI_OK) {
            const double hz = (double)V.xt_hz + f[cur].off;
            int o[SIG_MAX];
            const int n = sig_sorted(o);
            for(int k = 0; k < n; k++)
                if(fabs((double)V.sig[o[k]].hz - hz) < 1500.0) { rd_sel = k; ui_go_info(IK_SIG, o[k], now); return true; }
            toast("NOT IN THE LIST YET", now);
        }
        return true;
    }
    int o[SIG_MAX];
    const int n = sig_sorted(o);
    if(key == UI_RIGHT) { rd_lake = true; fish_lock = false; return true; }
    if(key == UI_OK) {
        if(n) ui_go_info(IK_SIG, o[rd_sel < n ? rd_sel : 0], now);
        else if(job_current() != JOB_CENSUS) mode_start(MD_READ, now);
        else ui_go_cfg(CP_SUB, now);
        return true;
    }
    if(!n) return key != UI_LEFT;
    if(key == UI_UP) { rd_sel = (rd_sel + n - 1) % n; return true; }
    if(key == UI_DOWN) { rd_sel = (rd_sel + 1) % n; return true; }
    return false;
}

static int sv_cur = -1;
static uint32_t sv_lo_seen, sv_hi_seen;
uint32_t survey_hz(int c) { return V.sv_lo + (uint32_t)((double)(V.sv_hi - V.sv_lo) * (2 * c + 1) / (2 * SV_BINS)); }
int sv_best(void)
{
    int best = 0;
    for(int c = 1; c < SV_BINS; c++) if(V.sv_pk[c] > V.sv_pk[best]) best = c;
    return best;
}
int survey_peaks(int *pk, int max)
{
    int sum = 0, cnt = 0, n = 0;
    for(int c = 0; c < SV_BINS; c++) if(V.sv_db[c] > -128) { sum += V.sv_db[c]; cnt++; }
    const int fl = cnt ? sum / cnt : -128;
    for(int c = 0; c < SV_BINS; c++) {
        const int v = V.sv_pk[c], l = c ? V.sv_pk[c - 1] : -128, r = c < SV_BINS - 1 ? V.sv_pk[c + 1] : -128;
        if(v < fl + 6 || v < l || v <= r) continue;
        int k;
        if(n < max) k = n++;
        else if(v <= V.sv_pk[pk[max - 1]]) continue;
        else k = max - 1;
        for(; k > 0 && V.sv_pk[pk[k - 1]] < v; k--) pk[k] = pk[k - 1];
        pk[k] = c;
    }
    return n;
}
static void draw_survey(uint32_t now, bool quiet, const char *title)
{
    clear();
    char t[24];
    if(V.sv_lo != sv_lo_seen || V.sv_hi != sv_hi_seen) { sv_lo_seen = V.sv_lo; sv_hi_seen = V.sv_hi; sv_cur = -1; }
    snprintf(t, sizeof(t), "%u", V.sv_pass);
    header(title, t);
    if(V.sv_hi <= V.sv_lo) { empty_card("radio stopped", "OK: START THE SWEEP"); return; }
    if(!V.sv_pass) {
        card(4, 16, W - 6, 50);
        text(10, 21, "sweeping", false);
        snprintf(t, sizeof(t), "%.2f-%.2f MHZ", V.sv_lo / 1e6, V.sv_hi / 1e6);
        small(10, 33, t, true);
        small(10, 41, quiet ? "RF HOLD: A KEY REDRAWS" : "FIRST PASS", true);
        return;
    }
    int lo = 127, hi = -128, sum = 0, cnt = 0;
    for(int c = 0; c < SV_BINS; c++) {
        if(V.sv_pk[c] > hi) hi = V.sv_pk[c];
        if(V.sv_db[c] > -128) { if(V.sv_db[c] < lo) lo = V.sv_db[c]; sum += V.sv_db[c]; cnt++; }
    }
    const int fl = cnt ? sum / cnt : lo;
    lo = (int)floorf((float)lo / 10.0f) * 10;
    hi = (int)ceilf((float)hi / 10.0f) * 10;
    if(hi - lo < 20) hi = lo + 20;
    const int c = sv_cur >= 0 ? sv_cur : (pk_col >= 0 && fresh(pk_t, now, 3000)) ? pk_col : sv_best();
    const int top = 11, bot = 30;
#define SVY(v) (bot - ((v) - lo) * (bot - top) / (hi - lo))
    int prev = -1;
    for(int x = 0; x < SV_BINS; x++) {
        int y = SVY(V.sv_db[x]), yp = SVY(V.sv_pk[x]);
        y = y < top ? top : y > bot ? bot : y;
        yp = yp < top ? top : yp > bot ? bot : yp;
        if(prev >= 0) line(x - 1, prev, x, y, true); else px(x, y, true);
        if(yp < y - 1) px(x, yp, true);
        prev = y;
    }
    for(int y = top; y <= bot; y += 2) flip(c, y);
    const int yp = SVY(V.sv_pk[c]);
    if(yp > top + 1) { px(c - 1, yp - 2, true); px(c + 1, yp - 2, true); px(c, yp - 1, true); }
#undef SVY
    snprintf(t, sizeof(t), "%d", hi);
    small(1, top + 1, t, true);
    snprintf(t, sizeof(t), "%d", lo);
    small(1, bot - 5, t, true);
    snprintf(t, sizeof(t), "PK %d %+d", V.sv_pk[c], V.sv_pk[c] - fl);
    if(!quiet && fresh(pk_t, now, 600) && c == pk_col) {
        const int w = small_w(t) + 3;
        fill(W - 1 - w, top, W - 1, top + 6, true);
        small(W - w + 1, top + 1, t, false);
    } else small(W - small_w(t), top + 1, t, true);
    const int wy0 = 32, rows = V.sv_pass < SV_WF ? (int)V.sv_pass : SV_WF;
    const int den = hi - fl - 2 > 8 ? hi - fl - 2 : 8;
    for(int r = 0; r < rows; r++) {
        const int8_t *row = V.sv_wf[(V.sv_pass - 1 - (unsigned)r) % SV_WF];
        for(int x = 0; x < SV_BINS; x++) if((row[x] - fl - 2) * 16 / den >= 5) px(x, wy0 + r, true);
    }
    hline(c - 1, c + 1, wy0 - 1, true);
    hline(c - 1, c + 1, wy0 + SV_WF, true);
    fill(0, 56, W - 1, H - 1, false);
    snprintf(t, sizeof(t), "%.2f", V.sv_lo / 1e6);
    small(0, 58, t, true);
    snprintf(t, sizeof(t), "%.2f", V.sv_hi / 1e6);
    small(W - small_w(t), 58, t, true);
    snprintf(t, sizeof(t), "OK %.3f", (double)survey_hz(c) / 1e6);
    const int w = small_w(t) + 4, x0 = (W - w) / 2;
    fill(x0, 56, x0 + w, H - 1, true);
    small(x0 + 2, 58, t, false);
}
static bool key_survey(int md, int key, uint32_t now)
{
    if(V.sv_hi <= V.sv_lo) {
        if(key == UI_OK) { mode_start(md, now); return true; }
        return key != UI_LEFT;
    }
    if(key == UI_LEFT || key == UI_RIGHT) {
        const int c = sv_cur >= 0 ? sv_cur : sv_best();
        sv_cur = (c + (key == UI_RIGHT ? 1 : SV_BINS - 1)) % SV_BINS;
        return true;
    }
    if(key == UI_OK) {
        const int c = sv_cur >= 0 ? sv_cur : (pk_col >= 0 && fresh(pk_t, now, 3000)) ? pk_col : sv_best();
        const uint32_t hz = (survey_hz(c) + 500u) / 1000u * 1000u;
        if(hz < 1000000000u) {
            CFG.sub_hz = hz;
            cfg_mark(CFGD_MAIN, now);
            ui_go_mode(MD_READ, now);
        } else {
            char c2[48];
            snprintf(c2, sizeof(c2), "census %.3f", hz / 1e6);
            snprintf(last_cmd, sizeof(last_cmd), "%s", c2);
            ui_job(c2, now);
            ui_show_mode(MD_READ, now);
        }
        return true;
    }
    if(key != UI_UP && key != UI_DOWN) return false;
    int pk[16];
    const int n = survey_peaks(pk, 16);
    if(!n) return true;
    int i = 0;
    if(sv_cur >= 0) { i = -1; for(int k = 0; k < n; k++) if(pk[k] == sv_cur) i = k; }
    if(sv_cur < 0) i = key == UI_DOWN && n > 1 ? 1 : 0;
    else if(i < 0) i = 0;
    else if(key == UI_UP) i = (i + n - 1) % n;
    else i = (i + 1) % n;
    sv_cur = pk[i];
    return true;
}

static int w_sel = -1;
static void draw_watch(uint32_t now, bool quiet, const char *title)
{
    clear();
    char t[32];
    unsigned keys = 0;
    int live = -1;
    const bool run = job_current() == JOB_WATCH;
    for(unsigned i = 0; i < V.w_n; i++) { keys += V.w[i].keyups; if(V.w[i].on && live < 0) live = (int)i; }
    snprintf(t, sizeof(t), "%u", keys);
    header(title, live >= 0 ? "ON AIR" : t);
    if(!V.w_n || !run) { empty_card("radio stopped", "OK: START LISTENING"); return; }
    const int rows = (int)V.w_n, rh = rows == 1 ? 45 : rows == 2 ? 22 : rows == 3 ? 15 : rows == 4 ? 11 : 9;
    for(int i = 0; i < rows; i++) {
        const int y = 11 + i * rh;
        const bool sel = i == w_sel, on = V.w[i].on || (!quiet && fresh(t_key[i], now, 400));
        char f[12], k[12];
        snprintf(f, sizeof(f), "%.3f", (double)V.w[i].hz / 1e6);
        snprintf(t, sizeof(t), "%+d", (int)lroundf(V.w[i].db - V.w[i].floor_db));
        snprintf(k, sizeof(k), "X%lu", (unsigned long)V.w[i].keyups);
        const int pw = small_w(t) + 4, px0 = W - 1 - pw;
        if(sel) { vline(0, y, y + (rh >= 14 ? 6 : rh - 2), true); vline(1, y + 1, y + (rh >= 14 ? 5 : rh - 3), true); }
        int hx0, hx1 = W - 1, hy0, hy1;
        if(rh >= 14) {
            const int e = text(3, y, f, false);
            small(e + 1, y + 2, "MHZ", true);
            small(px0 - 3 - small_w(k), y + 2, k, true);
            hx0 = 3; hy0 = y + 9; hy1 = y + rh - 3;
        } else {
            small(3, y + 1, f, true);
            small(px0 - 2 - small_w(k), y + 1, k, true);
            hx0 = 32; hx1 = px0 - 4 - small_w(k); hy0 = y; hy1 = y + rh - 2;
        }
        if(on) { fill(px0, y, W - 1, y + 6, true); small(px0 + 2, y + 1, t, false); }
        else { rframe(px0, y, W - 1, y + 6, true); small(px0 + 2, y + 1, t, true); }
        const int hw = hx1 - hx0;
        for(int x = 0; x <= hw; x++) {
            const int kk = HIST - 1 - (hw - x) * (HIST - 1) / (hw > 0 ? hw : 1);
            const int lv = V.w[i].hist[kk < 0 ? 0 : kk];
            const int yy = hy1 - lv * (hy1 - hy0) / 15;
            if(lv >= 8) vline(hx0 + x, yy, hy1, true);
            px(hx0 + x, yy, true);
        }
        if(rh >= 14) hline(hx0, hx1, hy1 + 1, true);
    }
    const int b = w_sel >= 0 && w_sel < rows ? w_sel : live >= 0 ? live : 0;
    char tag[12];
    if(V.w[b].on) snprintf(t, sizeof(t), "%.3f ON AIR", (double)V.w[b].hz / 1e6);
    else if(t_key[b]) snprintf(t, sizeof(t), "%.3f LAST %luS AGO", (double)V.w[b].hz / 1e6, (unsigned long)((now - t_key[b]) / 1000u));
    else snprintf(t, sizeof(t), "%.3f QUIET", (double)V.w[b].hz / 1e6);
    snprintf(tag, sizeof(tag), CFG.sub_lock && rows > 1 ? "LOCK" : "OK READ");
    strip(t, tag);
}
static bool key_watch(int md, int key, uint32_t now)
{
    const int n = (int)V.w_n;
    if(!n || job_current() != JOB_WATCH) {
        if(key == UI_OK) { mode_start(md, now); return true; }
        return key != UI_LEFT;
    }
    if(w_sel >= n) w_sel = -1;
    if(key == UI_UP) { w_sel = w_sel <= 0 ? n - 1 : w_sel - 1; return true; }
    if(key == UI_DOWN) { w_sel = w_sel < 0 || w_sel >= n - 1 ? 0 : w_sel + 1; return true; }
    if(key == UI_OK) {
        int b = w_sel >= 0 ? w_sel : 0;
        if(w_sel < 0) for(int i = 0; i < n; i++) if(t_key[i] && (!t_key[b] || t_key[i] > t_key[b])) b = i;
        CFG.sub_hz = V.w[b].hz;
        cfg_mark(CFGD_MAIN, now);
        ui_go_mode(MD_READ, now);
        return true;
    }
    return false;
}

static int sv_sel, sv_top;
static void draw_saved(void)
{
    const int files = (int)sub_saved_count();
    const int n = files + (int)CFG_SIG_N;
    clear();
    if(!n) {
        header("SAVED", "0");
        empty_card(sd_mounted() ? "nothing saved" : "no SD card", "READ: OK ON A SIGNAL, SAVE");
        return;
    }
    const int rows = 3;
    if(sv_sel >= n) sv_sel = n - 1;
    if(sv_sel < sv_top) sv_top = sv_sel;
    if(sv_sel >= sv_top + rows) sv_top = sv_sel - rows + 1;
    char label[21], detail[32];
    snprintf(label, sizeof(label), "%d/%d", sv_sel + 1, n);
    header("SAVED", label);
    for(int r = 0; r < rows && sv_top + r < n; r++) {
        const int k = sv_top + r, y = 11 + r * 15;
        const bool sel = k == sv_sel;
        if(k < files) {
            sub_saved_t f;
            if(!sub_saved_get((unsigned)k, &f)) continue;
            const int len = (int)strlen(f.file) - 4;
            snprintf(label, sizeof(label), "%.*s", len < 20 ? len : 20, f.file);
            snprintf(detail, sizeof(detail), "%.3f %s", f.signal.hz / 1e6,
                     f.signal.proto[0] ? f.signal.proto : f.signal.dev ? "2-FSK" : "OOK");
        } else {
            const cfg_sig_t *s = &CFG_SIG[n - 1 - k];
            snprintf(label, sizeof(label), "%s", s->name);
            snprintf(detail, sizeof(detail), "%.3f %s", s->hz / 1e6, mod_up(s->mod));
        }
        if(sel) { fill(0, y, W - 1, y + 14, true); text_dark(3, y + 1, label); }
        else text(3, y + 1, label, false);
        small(3, y + 9, detail, !sel);
    }
    strip(NULL, "OK INFO");
}

static int ms_sel, ms_pk = -1, ble_top;
static bool mesh_class_run(int md) { return job_current() == JOB_MESH && mesh_kind(V.mesh_preset, md == MD_BLE ? 'B' : md == MD_ZB ? 'Z' : 'L'); }
static bool ms_pkview;
static int mesh_sort_of(int md) { return md == MD_BLE || md == MD_ZB ? (CFG.s24_sort ? CFG.s24_sort : 1) % 3 : CFG.mesh_sort % 3; }
static void draw_packets(uint32_t now, const char *title)
{
    (void)now;
    clear();
    char t[40], tag[16];
    const unsigned nl = V.mesh_log_head < MESH_LOG ? V.mesh_log_head : MESH_LOG;
    snprintf(t, sizeof(t), "%u", V.mesh_pkts);
    header(title, t);
    snprintf(tag, sizeof(tag), "%.3f", V.mesh_hz / 1e6);
    if(!nl) {
        empty_card(job_current() == JOB_MESH ? "no packets yet" : "radio stopped", job_current() == JOB_MESH ? "LISTENING" : "OK: START LISTENING");
        return;
    }
    if(ms_pk >= (int)nl) ms_pk = (int)nl - 1;
    const int sel = ms_pk < 0 ? 0 : ms_pk;
    const int show = nl < 5 ? (int)nl : 5;
    int first = sel > show - 1 ? sel : show - 1;
    for(int r = 0; r < show; r++) {
        const int age = first - r;
        const unsigned k = (V.mesh_log_head - 1 - (unsigned)age) % MESH_LOG;
        const int y0 = 11 + r * 9;
        char l[22];
        snprintf(l, sizeof(l), "%.21s", V.mesh_log[k].s);
        if(age == sel && ms_pk >= 0) { fill(0, y0, W - 1, y0 + 8, true); text_dark(1, y0 + 1, l); }
        else text(1, y0 + 1, l, false);
    }
    snprintf(t, sizeof(t), "%u OK %u BAD", V.mesh_pkts, V.mesh_bad);
    strip(t, tag);
}
static void draw_nodes(uint32_t now, int md)
{
    const char *title = md == MD_BLE ? "BLE ADV" : md == MD_ZB ? "ZIGBEE" : "NODES";
    if(md == MD_PKTS || ms_pkview) { draw_packets(now, md == MD_PKTS ? "PACKETS" : title); return; }
    clear();
    char t[48], tag[16];
    const bool run = mesh_class_run(md);
    snprintf(t, sizeof(t), "%u", V.mesh_n);
    header(title, run ? t : "OFF");
    if(!run) { empty_card("radio stopped", "OK: START LISTENING"); return; }
    snprintf(tag, sizeof(tag), "%.3f", V.mesh_hz / 1e6);
    if(!V.mesh_n) {
        text(4, 14, "listening", false);
        if(V.mesh_floor == V.mesh_floor) {
            snprintf(t, sizeof(t), "%d", (int)lroundf(V.mesh_floor));
            const int e = big(4, 25, t, NULL, 1.0f);
            small(e + 3, 27, "DBM", true);
            small(e + 3, 34, "FLOOR", true);
        }
        snprintf(t, sizeof(t), "%s  %u BAD", mesh_preset_tag(V.mesh_preset), V.mesh_bad);
        strip(t, tag);
        return;
    }
    int o[MESH_MAX];
    const int nn = mesh_sorted(o, mesh_sort_of(md));
    if(ms_sel >= nn) ms_sel = nn - 1;
    if(md == MD_BLE) {
        row_t r[MESH_MAX] = {0};
        for(int k = 0; k < nn; k++) {
            const typeof(V.mesh[0]) *m = &V.mesh[o[k]];
            const char *label = nc_label(m->classified);
            snprintf(r[k].label, sizeof(r[k].label), "%.15s", *label ? label : m->name);
            snprintf(r[k].state, sizeof(r[k].state), "%d", m->rssi);
            snprintf(r[k].info, sizeof(r[k].info), "%.14s%s  %.5s", m->name, m->hint ? " ?" : "", m->last);
        }
        list_draw(title, NULL, r, nn, &ms_sel, &ble_top);
        strip(r[ms_sel].info, "OK INFO");
        return;
    }
    const int rows = 5, top = ms_sel < rows ? 0 : ms_sel - rows + 1;
    for(int r = 0; r < rows && top + r < nn; r++) {
        const int i = o[top + r], y = 11 + r * 9;
        const bool sel = top + r == ms_sel;
        if(sel) fill(0, y, W - 1, y + 8, true);
        else if(now - V.mesh[i].last_ms < 1500u) fill(0, y + 3, 1, y + 5, true);
        char nm[10], a[8], db[6], kd[6];
        snprintf(nm, sizeof(nm), "%.8s", V.mesh[i].name);
        if(sel) text_dark(3, y + 1, nm); else text(3, y + 1, nm, false);
        snprintf(kd, sizeof(kd), "%.5s", V.mesh[i].last);
        small(53, y + 2, kd, !sel);
        snprintf(db, sizeof(db), "%d", V.mesh[i].rssi);
        cell(109, y + 1, db, sel);
        age_str(a, sizeof(a), now - V.mesh[i].last_ms);
        small(W - 2 - small_w(a), y + 2, a, !sel);
    }
    const int i = o[ms_sel];
    const char k = (char)V.mesh[i].kind;
    if(k == 'B' || k == 'W') snprintf(t, sizeof(t), "X%u  %u NEAR", V.mesh[i].count, V.mesh_n);
    else if(k == 'Z') snprintf(t, sizeof(t), "LQI %d  X%u", V.mesh[i].snr, V.mesh[i].count);
    else snprintf(t, sizeof(t), "SNR %d HOP %u X%u%s", V.mesh[i].snr, V.mesh[i].hops, V.mesh[i].count, V.mesh[i].has_pos ? " POS" : "");
    strip(t, "OK INFO");
}
static int node_by_id(uint32_t id)
{
    for(unsigned i = 0; i < V.mesh_n && i < MESH_MAX; i++) if(V.mesh[i].id == id) return (int)i;
    return -1;
}
static bool key_nodes(int md, int key, uint32_t now)
{
    if(!mesh_class_run(md)) {
        if(key == UI_OK) { mode_start(md, now); return true; }
        if(md == MD_PKTS && key == UI_LEFT) { ui_show_mode(MD_NODES, now); return true; }
        return key != UI_LEFT;
    }
    const bool pk = md == MD_PKTS || ms_pkview;
    if(pk) {
        const int nl = (int)(V.mesh_log_head < MESH_LOG ? V.mesh_log_head : MESH_LOG);
        if(key == UI_LEFT) {
            if(md == MD_PKTS) ui_show_mode(MD_NODES, now);
            else ms_pkview = false;
            return true;
        }
        if(key == UI_UP && nl) { ms_pk = ms_pk < nl - 1 ? ms_pk + 1 : nl - 1; return true; }
        if(key == UI_DOWN) { ms_pk = ms_pk > 0 ? ms_pk - 1 : -1; return true; }
        if(key == UI_OK && nl) {
            const unsigned k = (V.mesh_log_head - 1 - (unsigned)(ms_pk < 0 ? 0 : ms_pk)) % MESH_LOG;
            const int n = V.mesh_log[k].id ? node_by_id(V.mesh_log[k].id) : -1;
            if(n >= 0) ui_go_info(IK_NODE, n, now);
            else toast("NO SENDER ID", now);
            return true;
        }
        return true;
    }
    int o[MESH_MAX];
    const int nn = mesh_sorted(o, mesh_sort_of(md));
    if(key == UI_RIGHT) {
        if(md == MD_NODES) ui_show_mode(MD_PKTS, now);
        else { ms_pkview = true; ms_pk = -1; }
        return true;
    }
    if(!nn) return key != UI_LEFT;
    if(key == UI_UP) { ms_sel = (ms_sel + nn - 1) % nn; return true; }
    if(key == UI_DOWN) { ms_sel = (ms_sel + 1) % nn; return true; }
    if(key == UI_OK) { ui_go_info(IK_NODE, o[ms_sel < nn ? ms_sel : 0], now); return true; }
    return false;
}

static void draw_link(uint32_t now)
{
    clear();
    const bool run = mesh_class_run(MD_NODES) && V.mesh_lora;
    header("P4 LINK", run ? mesh_preset_tag(V.mesh_preset) : "OFF");
    if(!run) { empty_card("radio stopped", "OK: START LISTENING"); return; }
    char t[32], u[12];
    if(V.mtx_armed) { fill(0, 10, 62, 18, true); text_dark(3, 11, "TX ARMED"); }
    else { rframe(0, 10, 62, 18, true); text(3, 11, V.mtx_latch ? "TX HOT" : "TX SAFE", false); }
    if(V.mtx_armed) snprintf(t, sizeof(t), "%d DBM", V.mtx_dbm);
    else if(V.mtx_latch && V.mtx_pa == V.mtx_pa) snprintf(t, sizeof(t), "PA %dC", (int)lroundf(V.mtx_pa));
    else snprintf(t, sizeof(t), "ARM: P4");
    text(W - 1 - (int)strlen(t) * 6, 11, t, false);
    icon(1, 20, &IC_ANT, true);
    snprintf(t, sizeof(t), "RX %u", V.mfwd);
    text(11, 20, t, false);
    if(V.mfwd) {
        age_str(u, sizeof(u), now - V.mfwd_ms);
        snprintf(t, sizeof(t), "%d %s", V.mfwd_rssi, u);
        text(W - 1 - (int)strlen(t) * 6, 20, t, false);
    }
    icon(1, 29, &IC_OUT, true);
    snprintf(t, sizeof(t), "TX %u", V.mtx_sent);
    text(11, 29, t, false);
    if(V.mtx_fail) snprintf(t, sizeof(t), "%u FAIL", V.mtx_fail);
    else if(V.mtx_sent) { age_str(u, sizeof(u), now - V.mtx_ms); snprintf(t, sizeof(t), "%uB %s", V.mtx_len, u); }
    else t[0] = 0;
    if(t[0]) text(W - 1 - (int)strlen(t) * 6, 29, t, false);
    icon(1, 38, &IC_TEMP, true);
    text(11, 38, "PA", false);
    const float pa = node_pa_c();
    if(pa == pa && pa > 0) snprintf(t, sizeof(t), "%dC %s", (int)lroundf(pa), hw_fan_on() ? "FAN ON" : "FAN OFF");
    else snprintf(t, sizeof(t), "%s", hw_fan_on() ? "FAN ON" : "FAN OFF");
    text(W - 1 - (int)strlen(t) * 6, 38, t, false);
    icon(1, 47, &IC_BLE, true);
    text(11, 47, link_up() ? "P4 LINKED" : "NO P4", false);
    if(V.mtx_q) { snprintf(t, sizeof(t), "Q%u", V.mtx_q); text(W - 1 - (int)strlen(t) * 6, 47, t, false); }
    const ml_lora *c = &V.mesh_cfg;
    snprintf(t, sizeof(t), "%.3f SF%d BW%d", V.mesh_hz / 1e6, c->sf, c->bw_hz / 1000);
    strip(t, NULL);
}
static bool key_link(int key, uint32_t now)
{
    if(!running_as(MD_LINK)) {
        if(key == UI_OK) { mode_start(MD_LINK, now); return true; }
        return key != UI_LEFT;
    }
    if(key == UI_OK) { toast(V.mtx_armed ? "ARMED BY THE P4" : "ARM FROM THE P4", now); return true; }
    if(key == UI_RIGHT) { ui_show_mode(MD_NODES, now); return true; }
    return key != UI_LEFT;
}

static void draw_wd(void)
{
    clear();
    header("DRIVE", wd_on() ? "ON" : "OFF");
    icon(3, 12, &IC_WIFI, true);
    textf(14, 13, false, "%u AP", V.wf_aps);
    icon(70, 12, &IC_BLE, true);
    textf(81, 13, false, "%u BLE", V.bl_devs);
    unsigned mx = 0;
    for(int c = 0; c < 13; c++) if(V.wf_ch[c] > mx) mx = V.wf_ch[c];
    const int base = 45, height = 19, pitch = 9;
    hline(3, 124, base, true);
    if(!mx) small(4, 28, wd_on() ? "WAITING FOR WIFI" : "OK STARTS WIFI + BLE", true);
    for(int c = 0; c < 13; c++) {
        const int bx = 7 + c * pitch;
        const int h = mx ? ((int)V.wf_ch[c] * height + (int)mx - 1) / (int)mx : 0;
        if(h > 0) fill(bx, base - h, bx + 5, base - 1, true);
        if(c == 0 || c == 5 || c == 10 || c == 12) smallf(bx, 48, "%d", c + 1);
    }
    small(61, 48, "WIFI CH", true);
    hints("BACK", wd_on() ? "APS" : "START", "MAP");
}
static int wl_sel[2], wl_top[2];
static void draw_wlist(uint32_t now, bool aps)
{
    const wd_item_t *t = aps ? V.ap : V.dev;
    const unsigned cnt = aps ? V.ap_n : V.dev_n;
    int o[WD_LIST];
    const int n = wd_sorted(t, cnt, o, CFG.wd_sort % 3, aps ? 0 : CFG.wd_filter % 3);
    if(!n) {
        clear();
        header(aps ? "WIFI APS" : "BLE DEVS", "0");
        if(!wd_on()) empty_card("scanner off", "OK: START WIFI + BLE");
        else empty_card(aps ? "no APs yet" : "nothing yet", CFG.wd_filter && !aps ? "FILTER IS ON (CONFIG)" : "SCANNING");
        return;
    }
    row_t r[WD_LIST];
    memset(r, 0, sizeof(r));
    const uint32_t s = now_s(now);
    for(int k = 0; k < n; k++) {
        const wd_item_t *e = &t[o[k]];
        const char *label = nc_label(e->kind);
        if(*label) snprintf(r[k].label, sizeof(r[k].label), "%.15s", label);
        else if(e->name[0]) snprintf(r[k].label, sizeof(r[k].label), "%.15s", e->name);
        else snprintf(r[k].label, sizeof(r[k].label), "%02X%02X%02X%02X%02X%02X", e->a[0], e->a[1], e->a[2], e->a[3], e->a[4], e->a[5]);
        snprintf(r[k].state, sizeof(r[k].state), "%d", e->rssi);
        char ag[8];
        age_str(ag, sizeof(ag), (s - e->last_s) * 1000u);
        const bool fresh_new = s - e->first_s < 60;
        if(*label) snprintf(r[k].info, sizeof(r[k].info), "%.14s%s X%u %.4s", e->name, e->hint ? " ?" : "", e->n, ag);
        else if(aps) snprintf(r[k].info, sizeof(r[k].info), "%sCH %u %.4s X%u %.3s", fresh_new ? "NEW " : "", e->ch, e->auth, e->n, ag);
        else snprintf(r[k].info, sizeof(r[k].info), "%sX%u %s", fresh_new ? "NEW " : "", e->n, ag);
        if(nc_category(e->kind) == NC_TRACKER) r[k].ic = &IC_EYE;
    }
    static const char *const SORTN[3] = {"STRONG", "NEW", "GONE"};
    list_draw(aps ? "WIFI APS" : "BLE DEVS", SORTN[CFG.wd_sort % 3], r, n, &wl_sel[aps ? 0 : 1], &wl_top[aps ? 0 : 1]);
}
static bool key_wlist(bool aps, int key, uint32_t now)
{
    const wd_item_t *t = aps ? V.ap : V.dev;
    int o[WD_LIST];
    const int n = wd_sorted(t, aps ? V.ap_n : V.dev_n, o, CFG.wd_sort % 3, aps ? 0 : CFG.wd_filter % 3);
    int *sel = &wl_sel[aps ? 0 : 1];
    if(!wd_on() && key == UI_OK) { mode_start(MD_DRIVE, now); return true; }
    if(key == UI_RIGHT) { CFG.wd_sort = (uint8_t)((CFG.wd_sort + 1) % 3); cfg_mark(CFGD_MAIN, now); return true; }
    if(!n) return key != UI_LEFT;
    if(key == UI_UP) { *sel = (*sel + n - 1) % n; return true; }
    if(key == UI_DOWN) { *sel = (*sel + 1) % n; return true; }
    if(key == UI_OK) { ui_go_info(aps ? IK_AP : IK_DEV, o[*sel < n ? *sel : 0], now); return true; }
    return false;
}

static void compass(int kx, int ky, int kr, float deg, bool arrow)
{
    circle(kx, ky, kr, true);
    fill(kx - 3, ky - kr - 1, kx + 3, ky - kr + 5, false);
    small(kx - 1, ky - kr, "N", true);
    if(arrow) {
        const float a = (deg - 90.0f) / 57.29578f;
        const int ex = kx + (int)lroundf(cosf(a) * (float)(kr - 3)), ey = ky + (int)lroundf(sinf(a) * (float)(kr - 3));
        line(kx, ky, ex, ey, true);
        const float b1 = a + 2.6f, b2 = a - 2.6f;
        line(ex, ey, ex + (int)lroundf(cosf(b1) * 4.0f), ey + (int)lroundf(sinf(b1) * 4.0f), true);
        line(ex, ey, ex + (int)lroundf(cosf(b2) * 4.0f), ey + (int)lroundf(sinf(b2) * 4.0f), true);
    }
    fill(kx - 1, ky - 1, kx + 1, ky + 1, true);
}
static void draw_gps(void)
{
    clear();
    char t[32];
    snprintf(t, sizeof(t), "%u/%u", V.gps_sats, V.gps_view);
    header("GPS", t);
    const int kx = 110, ky = 32, kr = 14;
    if(V.gps_fix) {
        snprintf(t, sizeof(t), "%.5f %c", fabs(V.lat), V.lat < 0 ? 'S' : 'N');
        text(2, 13, t, false);
        snprintf(t, sizeof(t), "%.5f %c", fabs(V.lon), V.lon < 0 ? 'W' : 'E');
        text(2, 22, t, false);
        if(CFG.gps_units) snprintf(t, sizeof(t), "%dFT", (int)lroundf(V.alt * 3.28084f));
        else snprintf(t, sizeof(t), "%dM", (int)lroundf(V.alt));
        text(2, 33, t, false);
        snprintf(t, sizeof(t), "HDOP %.1f", (double)V.gps_hdop);
        small(2, 43, t, true);
        snprintf(t, sizeof(t), "%d", (int)lroundf(CFG.gps_units ? V.gps_kmh * 0.621371f : V.gps_kmh));
        const int e = text(48, 33, t, false);
        small(e + 2, 35, CFG.gps_units ? "MPH" : "KM/H", true);
        compass(kx, ky, kr, V.gps_course, V.gps_kmh >= 2.0f);
        if(V.gps_kmh >= 2.0f) { snprintf(t, sizeof(t), "%03d", (int)lroundf(V.gps_course) % 360); small(kx - small_w(t) / 2, 49, t, true); }
        if(CFG.gps_track) { snprintf(t, sizeof(t), "TRK %uS", TRACK_S[CFG.gps_track % 4]); small(48, 43, t, true); }
    } else {
        text(2, 13, "no fix yet", false);
        snprintf(t, sizeof(t), "%u", V.gps_view);
        const int e = big(2, 26, t, NULL, 1.0f);
        small(e + 3, 28, "IN VIEW", true);
        small(e + 3, 36, V.gps_sats ? "LOCKING" : "SEARCHING", true);
        compass(kx, ky, kr, 0, false);
    }
    snprintf(t, sizeof(t), "%.8s %.8s", V.utc[0] ? V.utc : "--:--:--", V.date[0] ? V.date + 2 : "");
    strip(t, hw_pps_locked() ? "PPS" : "NO PPS");
}
static int wp_sel, wp_top;
static void draw_wpts(void)
{
    const int n = (int)CFG_WP_N;
    if(!n) {
        clear();
        header("WAYPOINTS", "0");
        empty_card("no waypoints", "GPS > MARK HERE SAVES ONE");
        return;
    }
    row_t r[CFG_WPT];
    memset(r, 0, sizeof(r));
    for(int k = 0; k < n; k++) {
        const cfg_wpt_t *w = &CFG_WP[n - 1 - k];
        snprintf(r[k].label, sizeof(r[k].label), "%s", w->name);
        r[k].ic = &IC_PIN;
        if(V.gps_fix) {
            char d[12];
            dist_str(d, sizeof(d), gps_dist_m(V.lat, V.lon, e6(w->lat), e6(w->lon)));
            snprintf(r[k].state, sizeof(r[k].state), "%.7s", d);
            snprintf(r[k].info, sizeof(r[k].info), "%.4f %.4f  %03.0f", e6(w->lat), e6(w->lon), gps_bearing(V.lat, V.lon, e6(w->lat), e6(w->lon)));
        } else snprintf(r[k].info, sizeof(r[k].info), "%.5f %.5f", e6(w->lat), e6(w->lon));
    }
    list_draw("WAYPOINTS", NULL, r, n, &wp_sel, &wp_top);
}

static int nap_sel, nap_top;
static void draw_nap(void)
{
    const int n = apps_count(), run = apps_running();
    if(!n) {
        clear();
        header("SD APPS", "0");
        card(3, 14, W - 7, 50);
        text(9, 19, sd_mounted() ? "no apps yet" : "no SD card", false);
        small(9, 32, "COPY .NAP FILES TO /APPS", true);
        small(9, 40, "OR SEND: APP PUT NAME", true);
        return;
    }
    row_t r[16];
    memset(r, 0, sizeof(r));
    int k = 0;
    for(int i = 0; i < n && k < 16; i++, k++) {
        snprintf(r[k].label, sizeof(r[k].label), "%.15s", apps_name(i));
        const bool open = apps_native(i) && napp_is_open(apps_name(i));
        snprintf(r[k].state, sizeof(r[k].state), "%s", i == run ? "RUN" : open ? "OPEN" : "");
        if(apps_native(i)) r[k].ic = &IC_CHIP;
        snprintf(r[k].info, sizeof(r[k].info), "%.29s", apps_info(i));
        r[k].chevron = true;
    }
    list_draw("SD APPS", NULL, r, k, &nap_sel, &nap_top);
    if(run >= 0) {
        char b[40];
        snprintf(b, sizeof(b), "%.15s %.14s", apps_row(run, apps_running_row()), apps_doing());
        strip(b, NULL);
    }
}

static unsigned log_end;
static void draw_log(uint32_t now, bool quiet)
{
    clear();
    char t[12];
    static char l[LOGN][22];
    const unsigned count = log_snapshot(l);
    if(log_end && count >= LOGN && log_end < count - LOGN + 6) log_end = count - LOGN + 6;
    const unsigned end = log_end ? log_end : count;
    if(log_end) snprintf(t, sizeof(t), "BACK %u", count - log_end);
    else snprintf(t, sizeof(t), "%lu", (unsigned long)V.events);
    header("LOG", t);
    const int slide = (quiet || log_end) ? 0 : (int)((1.0f - age01(t_log, now, 160)) * 9.0f);
    for(int i = 0; i < 6; i++) {
        if(end < (unsigned)(6 - i)) continue;
        const unsigned k = (end - 5 + (unsigned)i) % LOGN;
        const int y = 11 + i * 9 + slide;
        if(y > H - 8) continue;
        if(i == 5) {
            fill(0, y - 1, W - 1, y + 7, true);
            text_dark(3, y, l[k]);
            for(int r = y - 1; r <= y + 7; r++) px(1, r, false);
        } else text(3, y, l[k], false);
    }
}
static bool key_log(int key)
{
    const unsigned count = log_total();
    const unsigned lo = count > LOGN ? count - LOGN + 6 : 6;
    if(key == UI_OK) { log_end = 0; return true; }
    if(count <= 6) { log_end = 0; return key != UI_LEFT; }
    if(key != UI_UP && key != UI_DOWN && key != UI_RIGHT) return false;
    const int steps = key == UI_RIGHT ? 5 : 1;
    const bool back = key == UI_UP || key == UI_RIGHT;
    for(int s = 0; s < steps; s++) {
        if(back) log_end = (log_end ? log_end : count) - 1;
        else if(log_end) log_end++;
        if(log_end && log_end < lo) log_end = lo;
        if(log_end >= count) log_end = 0;
    }
    return true;
}

static void sys_row(int y, const icon_t *ic, const char *label, const char *val)
{
    icon(1, y, ic, true);
    text(11, y, label, false);
    text(W - 1 - (int)strlen(val) * 6, y, val, false);
}
static void draw_status(uint32_t now)
{
    clear();
    char t[32], u[12];
    const uint32_t up = now / 1000u;
    snprintf(u, sizeof(u), "%lu:%02lu", (unsigned long)(up / 3600u), (unsigned long)(up / 60u % 60u));
    header("STATUS", u);
    const float v = node_battery_v(), pa = node_pa_c();
    if(v == v && v > 5.5f) snprintf(t, sizeof(t), "%.2fV PACK", (double)v);
    else snprintf(t, sizeof(t), "USB, NO PACK");
    sys_row(11, &IC_BATT, "BATT", t);
    const int fm = hw_fan_mode();
    if(pa == pa) snprintf(t, sizeof(t), "%dC %s", (int)lroundf(pa), hw_fan_on() ? "FAN ON" : "FAN OFF");
    else snprintf(t, sizeof(t), "%s", hw_fan_on() ? "FAN ON" : "FAN OFF");
    sys_row(20, &IC_TEMP, "PA", t);
    snprintf(t, sizeof(t), "%s", hw_fan_name(fm));
    sys_row(29, &IC_GEAR, "FAN MODE", t);
    unsigned in = 0, ps = 0;
    node_heap(&in, &ps);
    snprintf(t, sizeof(t), "%uK %.1fM", in / 1024u, ps / 1048576.0);
    sys_row(38, &IC_GRID, "MEM", t);
    if(V.radio_ok) snprintf(t, sizeof(t), "%u.%u %dMHZ", V.lr_major, V.lr_minor, V.session_khz / 1000);
    else snprintf(t, sizeof(t), "DOWN");
    sys_row(47, &IC_CHIP, "LR2021", t);
    const int sd = sd_state();
    snprintf(t, sizeof(t), "LED %s  %s", hw_led_name(hw_led_mode()), sd == SD_LOGGING ? "SD LOG" : sd == SD_OFF ? "SD IDLE" : sd == SD_FAULT ? "SD ERR" : "NO SD");
    strip(t, "FW " NODE_FW);
}

#define BV_N 24
static float bv[BV_N];
static uint32_t bv_t[BV_N];
static int bv_n, bv_head;
static uint32_t bv_last;
static void bv_sample(uint32_t now)
{
    if(bv_last && now - bv_last < 30000u) return;
    bv_last = now ? now : 1;
    const float v = node_battery_v();
    if(!(v == v) || v < 3.0f) return;
    bv[bv_head] = v;
    bv_t[bv_head] = now;
    bv_head = (bv_head + 1) % BV_N;
    if(bv_n < BV_N) bv_n++;
}
static float bv_slope_per_h(void)
{
    if(bv_n < 4) return 0;
    const int a = (bv_head - bv_n + BV_N) % BV_N, b = (bv_head - 1 + BV_N) % BV_N;
    const float dt = (float)(bv_t[b] - bv_t[a]) / 3600000.0f;
    return dt > 0.02f ? (bv[b] - bv[a]) / dt : 0;
}
static void draw_power(void)
{
    clear();
    char t[32];
    const float v = node_battery_v();
    const bool ok = v == v && v > 3.0f;
    const bool two = ok && v > 5.5f;
    header("POWER", !ok ? "USB" : two ? "2S PACK" : "1S CELL");
    if(!ok || (!two && v > 4.4f)) {
        empty_card("no battery", "ON USB POWER");
        return;
    }
    const float lo = two ? 6.6f : 3.3f, hi = two ? 8.3f : 4.15f;
    float pct = (v - lo) / (hi - lo) * 100.0f;
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    snprintf(t, sizeof(t), "%.2f", (double)v);
    const int e = big(3, 13, t, NULL, 1.0f);
    small(e + 2, 15, "V", true);
    snprintf(t, sizeof(t), "%d%%", (int)lroundf(pct));
    text(W - 2 - (int)strlen(t) * 6, 13, t, false);
    rframe(3, 32, W - 4, 40, true);
    const int bw = (int)((float)(W - 10) * pct / 100.0f);
    if(bw > 0) fill(5, 34, 5 + bw, 38, true);
    const float s = bv_slope_per_h();
    if(s < -0.005f) {
        const float hrs = (v - lo) / -s;
        snprintf(t, sizeof(t), "~%dH %02dM LEFT", (int)hrs, (int)((hrs - (int)hrs) * 60.0f));
        text(3, 44, t, false);
        snprintf(t, sizeof(t), "%.2fV/H", (double)s);
    } else if(bv_n < 4) {
        text(3, 44, "runtime soon", false);
        snprintf(t, sizeof(t), "%d/4 SAMPLES", bv_n);
    } else {
        text(3, 44, "holding steady", false);
        snprintf(t, sizeof(t), "%+.2fV/H", (double)s);
    }
    const float pa = node_pa_c();
    char tag[12];
    if(pa == pa) snprintf(tag, sizeof(tag), "PA %dC", (int)pa);
    else snprintf(tag, sizeof(tag), "PA --");
    strip(t, tag);
}
static void draw_storage(void)
{
    clear();
    const int st = sd_state();
    header("STORAGE", st == SD_LOGGING ? "LOGGING" : st == SD_OFF ? "IDLE" : st == SD_FAULT ? "ERROR" : "NONE");
    if(st == SD_NONE) { empty_card("no SD card", "FAT32 CARD, THEN REBOOT"); return; }
    unsigned card_mb = 0, free_mb = 0, session = 0, queued = 0;
    sd_info(&card_mb, &free_mb, &session, &queued);
    char t[32];
    icon(1, 12, &IC_DISK, true);
    snprintf(t, sizeof(t), card_mb >= 1024 ? "%.1f GB" : "%.0f MB", card_mb >= 1024 ? card_mb / 1024.0 : (double)card_mb);
    sys_row(12, &IC_DISK, "CARD", t);
    snprintf(t, sizeof(t), free_mb >= 1024 ? "%.1f GB" : "%.0f MB", free_mb >= 1024 ? free_mb / 1024.0 : (double)free_mb);
    sys_row(21, &IC_GRID, "FREE", t);
    snprintf(t, sizeof(t), "%04u", session);
    sys_row(30, &IC_LINES, "SESSION", t);
    snprintf(t, sizeof(t), "%u", queued);
    sys_row(39, &IC_OUT, "WAITING", t);
    snprintf(t, sizeof(t), "%u SAVED %u WPTS", CFG_SIG_N, CFG_WP_N);
    strip(t, "/NODE");
}

static int8_t sig_rh[SIG_LV];
static int ik = IK_NONE, ii;
static bool del_arm, replay_page, save_wait;
static uint32_t info_id, save_at, save_id;
static unsigned repeat_count = 1;
static sub_saved_t selected_file;
static uint32_t del_t;
static int nap_row, nap_rtop;
void info_open(int kind, int idx)
{
    ik = kind;
    ii = idx;
    del_arm = replay_page = save_wait = false;
    info_id = kind == IK_SIG && idx >= 0 && idx < SIG_MAX ? V.sig[idx].id : 0;
    nap_row = nap_rtop = 0;
    if(kind == IK_DRONE) drui_info_open(idx);
    if(kind == IK_PAGER || kind == IK_METER) rxui_open(kind == IK_METER, (unsigned)idx);
    if(kind == IK_SUBFILE && !sub_saved_get((unsigned)idx, &selected_file)) ik = IK_NONE;
}
int info_kind(void) { return ik; }

static void save_sig(int s, uint32_t now)
{
    const typeof(V.sig[0]) *g = &V.sig[s];
    for(unsigned i = 0; i < CFG_SIG_N; i++)
        if(CFG_SIG[i].mod == g->mod && (CFG_SIG[i].hz > g->hz ? CFG_SIG[i].hz - g->hz : g->hz - CFG_SIG[i].hz) < 2000u) {
            char t[24];
            snprintf(t, sizeof(t), "HAVE IT: %.12s", CFG_SIG[i].name);
            toast(t, now);
            return;
        }
    cfg_sig_t c;
    memset(&c, 0, sizeof(c));
    c.hz = g->hz; c.baud = g->baud; c.dev = g->dev; c.db = g->db; c.snr = g->snr; c.mod = g->mod;
    c.lat = g->lat; c.lon = g->lon;
    if(!c.lat && !c.lon && V.gps_fix) { c.lat = (int32_t)lround(V.lat * 1e6); c.lon = (int32_t)lround(V.lon * 1e6); }
    utc_now(&c.utc_day, &c.utc_s);
    fish_name(c.name, sizeof(c.name), g->hz ^ ((uint32_t)g->baud << 16) ^ g->mod ^ now);
    cfg_sig_add(&c);
    cfg_mark(CFGD_SIG, now);
    char l[160];
    snprintf(l, sizeof(l), "%s,%s,%lu,%s,%u,%u,%d,%d,%.6f,%.6f", stamp(), c.name, (unsigned long)c.hz, cen_mod_name(c.mod), c.baud, c.dev, c.db, c.snr, e6(c.lat), e6(c.lon));
    sd_put(SDF_SAVED, l);
    ui_emit("UI save %.4f %s baud=%u name=%s", c.hz / 1e6, cen_mod_name(c.mod), c.baud, c.name);
    char t[24];
    snprintf(t, sizeof(t), "SAVED %.14s", c.name);
    toast(t, now);
}
static void log_sig(int s, uint32_t now)
{
    const typeof(V.sig[0]) *g = &V.sig[s];
    char l[160];
    snprintf(l, sizeof(l), "%s,%lu,%s,%u,%u,%d,%d,%u,%lu,%lu,%.6f,%.6f", stamp(), (unsigned long)g->hz, cen_mod_name(g->mod), g->baud, g->dev, g->db,
             g->snr, g->n, (unsigned long)((now - g->first_ms) / 1000u), (unsigned long)((now - g->last_ms) / 1000u), e6(g->lat), e6(g->lon));
    sd_put(SDF_HEARD, l);
    ui_emit("UI log sig %.4f %s baud=%u dbfs=%d snr=%d n=%u", g->hz / 1e6, cen_mod_name(g->mod), g->baud, g->db, g->snr, g->n);
    toast(sd_mounted() ? "LOGGED TO SD" : "LOGGED (NO SD)", now);
}
static void node_line(int i, uint32_t now, char *l, size_t n)
{
    snprintf(l, n, "%s,%c,%08lx,%s,%d,%d,%u,%u,%lu,%.6f,%.6f", stamp(), V.mesh[i].kind ? V.mesh[i].kind : '?', (unsigned long)V.mesh[i].id, V.mesh[i].name,
             V.mesh[i].rssi, V.mesh[i].snr, V.mesh[i].hops, V.mesh[i].count, (unsigned long)((now - V.mesh[i].last_ms) / 1000u),
             V.mesh[i].has_pos ? e6(V.mesh[i].lat) : 0.0, V.mesh[i].has_pos ? e6(V.mesh[i].lon) : 0.0);
}

static void draw_pulses(const uint8_t *plot, int top, int baseline)
{
    for(int x = 0; x < SUB_PLOT; x++) {
        const int col = 2 + x;
        if(plot[x] & 2) vline(col, top, baseline - 1, true);
        else if(plot[x] & 1) px(col, baseline, true);
    }
}

static void replay_draw(const sub_signal_t *s)
{
    const sub_tx_view_t v = sub_tx_view();
    const bool saved = ik == IK_SUBFILE;
    const char *mod = s->dev ? "2-FSK" : "OOK";
    char t[30];
    clear();
    header("REPLAY", NULL);
    if(v.hot) text(3, 13, "PA HOT", false);
    else if(!v.armed) text(3, 13, "DISARMED", false);
    else {
        snprintf(t, sizeof(t), "ARMED %d DBM", v.dbm);
        text(2, 13, t, false);
    }
    snprintf(t, sizeof(t), "%.3f %s", s->hz / 1e6, mod);
    small(W - 2 - small_w(t), 14, t, true);
    if(saved) small(2, 22, selected_file.file, true);
    else smallf(2, 22, "CAPTURE %lu  %s", (unsigned long)info_id, s->proto);

    if(!v.armed) {
        if(v.hot) small(3, 30, "WAIT FOR PA TO COOL", true);
        small(3, v.hot ? 37 : 31, "ARM VIA P4 LINK OR USB SUB ARM", true);
    } else if(saved) draw_pulses(selected_file.plot, 29, 39);
    else {
        uint8_t plot[SUB_PLOT];
        unsigned us;
        if(sub_plot((unsigned)ii, info_id, plot, &us)) draw_pulses(plot, 29, 39);
        else small(3, 31, "CAPTURE EXPIRED", true);
    }

    const bool same = saved ? !strcmp(v.file, selected_file.file) : v.id == info_id;
    if(v.sending && !same) small(3, 43, "OTHER REPLAY ACTIVE", true);
    else if(same && v.total) {
        smallf(3, 43, "%.18s %u/%u", v.sending ? "SENDING" : upper(v.result), v.done, v.total);
        rframe(3, 49, W - 4, 55, true);
        if(v.done) fill(5, 51, 4 + (W - 10) * v.done / v.total, 53, true);
        if(v.armed && !v.sending) {
            snprintf(t, sizeof(t), "REPEATS %u", repeat_count);
            small(W - 3 - small_w(t), 43, t, true);
        }
    } else {
        if(same && v.result[0]) small(3, 42, upper(v.result), true);
        if(v.armed && !v.sending) smallf(3, 49, "REPEATS %u  UP/DOWN", repeat_count);
    }
    hints("BACK", v.sending ? "STOP" : v.armed ? "SEND" : NULL, NULL);
}

static bool replay_key(int key)
{
    if(!replay_page) return false;
    const sub_tx_view_t v = sub_tx_view();
    char cmd[64];
    switch(key) {
    case UI_LEFT: case UI_BACK: replay_page = false; return true;
    case UI_UP: if(!v.sending && repeat_count < SUB_REPEAT_MAX) repeat_count++; return true;
    case UI_DOWN: if(!v.sending && repeat_count > 1) repeat_count--; return true;
    case UI_OK:
        if(v.sending) ui_run("stop");
        else if(v.armed) {
            if(ik == IK_SUBFILE) snprintf(cmd, sizeof(cmd), "sub replay %s %u", selected_file.file, repeat_count);
            else snprintf(cmd, sizeof(cmd), "sub play %lu %u", (unsigned long)info_id, repeat_count);
            ui_run(cmd);
        }
        return true;
    default: return true;
    }
}

static void info_subfile(void)
{
    const sub_saved_t *f = &selected_file;
    if(replay_page) { replay_draw(&f->signal); return; }
    char freq[18];
    snprintf(freq, sizeof(freq), "%.3f", f->signal.hz / 1e6);
    clear();
    header("SAVED", freq);
    text(3, 15, f->signal.proto[0] ? f->signal.proto : f->signal.dev ? "2-FSK" : "OOK", false);
    smallf(3, 29, "%.30s", f->file);
    smallf(3, 42, "%u EDGES", f->signal.n);
    hints("BACK", "REPLAY", NULL);
}

static void info_sig(uint32_t now)
{
    int o[SIG_MAX];
    const int n = sig_sorted(o);
    int k = -1;
    for(int j = 0; j < n; j++) if(o[j] == ii) k = j;
    if(k < 0 || V.sig[ii].id != info_id) {
        clear(); header("SIGNAL", NULL); empty_note("capture expired", "LEFT: READ");
        return;
    }
    const typeof(V.sig[0]) *g = &V.sig[ii];
    if(replay_page) { replay_draw(&g->raw); return; }
    uint8_t plot[SUB_PLOT];
    unsigned us;
    if(g->raw.n && sub_plot((unsigned)ii, info_id, plot, &us)) {
        char freq[18];
        snprintf(freq, sizeof(freq), "%.3f", g->hz / 1e6);
        clear();
        header("SIGNAL", freq);
        text(2, 12, g->raw.proto[0] ? g->raw.proto : mod_up(g->mod), false);
        if(g->raw.value[0]) small(2, 21, g->raw.value, true);
        draw_pulses(plot, 28, 44);
        smallf(2, 48, "%u EDGES  %.1f MS VIEW", g->raw.n, us / 1000.0);
        hints("WATCH", "SAVE", "REPLAY");
        return;
    }
    clear();
    char t[32];
    snprintf(t, sizeof(t), "%d/%d", k + 1, n);
    header("SIGNAL", t);
    snprintf(t, sizeof(t), "%.3f", g->hz / 1e6);
    int e = big(2, 12, t, NULL, 1.0f);
    small(e + 2, 12, "MHZ", true);
    const int cx = 96;
    small(cx, 12, mod_up(g->mod), true);
    if(g->baud) smallf(cx, 19, "%uBD", g->baud);
    if(g->dev) smallf(cx, 26, "DEV %.1fK", g->dev / 1000.0);
    else if(g->dur_ms) smallf(cx, 26, "%uMS", g->dur_ms);
    const int n_lv = g->lv_n < SIG_LV ? g->lv_n : SIG_LV;
    for(int j = 0; j < n_lv; j++) sig_rh[j] = g->lv[(g->lv_n - n_lv + j) % SIG_LV];
    hline(2, 70, 45, true);
    if(n_lv) spark(2, 31, 70, 44, sig_rh, n_lv, 0, 30);
    smallf(76, 31, "SNR +%d", g->snr);
    smallf(76, 38, "%dDBFS", g->db);
    char a[8];
    age_str(a, sizeof(a), now - g->last_ms);
    smallf(76, 45, "X%u %s", g->n, a);
    if(g->lat || g->lon) smallf(2, 48, "%.5f %.5f", e6(g->lat), e6(g->lon));
    else small(2, 48, V.gps_fix ? "FIX CAME LATER" : "NO GPS FIX", true);
    hints("WATCH", "SAVE", "LOG");
}
static bool key_sig(int key, uint32_t now)
{
    if(replay_page) return replay_key(key);
    int o[SIG_MAX];
    const int n = sig_sorted(o);
    int k = -1;
    for(int j = 0; j < n; j++) if(o[j] == ii) k = j;
    if(k < 0 || V.sig[ii].id != info_id) return false;
    switch(key) {
    case UI_UP: info_open(IK_SIG, o[(k + n - 1) % n]); return true;
    case UI_DOWN: info_open(IK_SIG, o[(k + 1) % n]); return true;
    case UI_OK:
        if(V.sig[ii].raw.n) {
            char cmd[40];
            if(!sd_mounted()) { toast("NO SD CARD", now); return true; }
            snprintf(cmd, sizeof(cmd), "sub save %lu", (unsigned long)info_id);
            ui_run(cmd);
            save_wait = true;
            save_at = now;
            save_id = info_id;
            toast("SAVING", now);
        } else save_sig(ii, now);
        return true;
    case UI_RIGHT:
        if(V.sig[ii].raw.n) { repeat_count = 1; replay_page = true; }
        else log_sig(ii, now);
        return true;
    case UI_LEFT:
        CFG.sub_hz = (V.sig[ii].hz + 500u) / 1000u * 1000u;
        cfg_mark(CFGD_MAIN, now);
        if(CFG.sub_hz < 1000000000u) ui_go_mode(MD_WATCH, now);
        else toast("WATCH IS SUB-GHZ", now);
        return true;
    default: return false;
    }
}

static void info_saved(uint32_t now)
{
    const int n = (int)CFG_SIG_N;
    if(ii < 0 || ii >= n) { ik = IK_NONE; return; }
    const cfg_sig_t *s = &CFG_SIG[ii];
    clear();
    char t[32];
    snprintf(t, sizeof(t), "%d/%d", n - ii, n);
    header("SAVED", t);
    text(2, 12, s->name, false);
    snprintf(t, sizeof(t), "%.3f", s->hz / 1e6);
    const int e = big(2, 21, t, NULL, 1.0f);
    small(e + 2, 21, "MHZ", true);
    small(96, 21, mod_up(s->mod), true);
    if(s->baud) smallf(96, 28, "%uBD", s->baud);
    smallf(96, 35, "+%dDB", s->snr);
    if(s->utc_day) smallf(2, 40, "%04u-%02u-%02u %02u:%02u UTC", (unsigned)(s->utc_day / 10000), (unsigned)(s->utc_day / 100 % 100), (unsigned)(s->utc_day % 100), (unsigned)(s->utc_s / 3600), (unsigned)(s->utc_s / 60 % 60));
    if(s->lat || s->lon) {
        if(V.gps_fix) {
            char d[12];
            dist_str(d, sizeof(d), gps_dist_m(V.lat, V.lon, e6(s->lat), e6(s->lon)));
            smallf(2, 47, "%.5f %.5f %s", e6(s->lat), e6(s->lon), d);
        } else smallf(2, 47, "%.5f %.5f", e6(s->lat), e6(s->lon));
    }
    const bool armed = del_arm && fresh(del_t, now, 3000);
    hints("WATCH", "READ", armed ? "DEL?" : "DEL");
}
static bool key_saved(int key, uint32_t now)
{
    const int n = (int)CFG_SIG_N;
    if(ii < 0 || ii >= n) return false;
    if(key != UI_RIGHT) del_arm = false;
    switch(key) {
    case UI_UP: ii = (ii + 1) % n; return true;
    case UI_DOWN: ii = (ii + n - 1) % n; return true;
    case UI_LEFT: CFG.sub_hz = CFG_SIG[ii].hz; cfg_mark(CFGD_MAIN, now); ui_go_mode(MD_WATCH, now); return true;
    case UI_OK:
        CFG.sub_hz = CFG_SIG[ii].hz;
        cfg_mark(CFGD_MAIN, now);
        ui_go_mode(MD_READ, now);
        return true;
    case UI_RIGHT:
        if(del_arm && fresh(del_t, now, 3000)) {
            cfg_sig_del((unsigned)ii);
            cfg_mark(CFGD_SIG, now);
            toast("DELETED", now);
            del_arm = false;
            if(!CFG_SIG_N) { ik = IK_NONE; return true; }
            if(ii >= (int)CFG_SIG_N) ii = (int)CFG_SIG_N - 1;
        } else { del_arm = true; del_t = now ? now : 1; toast_notice("RIGHT AGAIN: DELETE", now); }
        return true;
    default: return false;
    }
}

static void info_node(uint32_t now)
{
    if(ii < 0 || ii >= (int)V.mesh_n) { ik = IK_NONE; return; }
    const typeof(V.mesh[0]) *m = &V.mesh[ii];
    clear();
    char t[40], nm[10];
    snprintf(nm, sizeof(nm), "%.9s", m->name[0] ? m->name : "?");
    const char k = (char)m->kind;
    header(upper(nm), k == 'C' ? "MC" : k == 'T' ? "MT" : k == 'B' ? "BLE" : k == 'Z' ? "ZB" : k == 'W' ? "ZW" : "LORA");
    smallf(2, 12, "ID %08lX", (unsigned long)m->id);
    smallf(64, 12, "RSSI %d", m->rssi);
    smallf(64, 19, k == 'Z' ? "LQI %d" : "SNR %d", m->snr);
    if(k == 'T' || k == 'C') smallf(2, 19, "HOPS %u  X%u", m->hops, m->count);
    else smallf(2, 19, "X%u", m->count);
    int8_t rh[WD_RH];
    const int nr = m->rh_n < WD_RH ? m->rh_n : WD_RH;
    for(int j = 0; j < nr; j++) rh[j] = m->rh[(m->rh_n - nr + j) % WD_RH];
    hline(2, 60, 37, true);
    if(nr) spark(2, 26, 60, 36, rh, nr, -120, -30);
    char a[8];
    age_str(a, sizeof(a), now - m->last_ms);
    smallf(64, 26, "%s AGO", a);
    if(m->has_pos && V.gps_fix) {
        char d[12];
        const double la = e6(m->lat), lo = e6(m->lon);
        dist_str(d, sizeof(d), gps_dist_m(V.lat, V.lon, la, lo));
        smallf(64, 33, "%s %03.0f", d, gps_bearing(V.lat, V.lon, la, lo));
    } else if(m->has_pos) smallf(64, 33, "HAS POSITION");
    if(k == 'B' && m->classified) {
        small(2, 41, nc_label(m->classified), true);
        if(m->hint) small(2, 49, "UNVERIFIED HINT", true);
        hints(NULL, NULL, "LOG");
        return;
    }
    int y = 40;
    for(unsigned q = 0; q < MESH_LOG && y <= 47; q++) {
        const unsigned kk = (V.mesh_log_head - 1 - q) % MESH_LOG;
        if(q >= V.mesh_log_head) break;
        if(V.mesh_log[kk].id != m->id) continue;
        snprintf(t, sizeof(t), "%.31s", V.mesh_log[kk].s);
        small(2, y, t, true);
        y += 7;
    }
    hints(NULL, m->has_pos ? "MARK" : NULL, "LOG");
}
static bool key_node(int key, uint32_t now)
{
    const int n = (int)V.mesh_n;
    if(ii < 0 || ii >= n) return false;
    int o[MESH_MAX];
    const int nn = mesh_sorted(o, mesh_sort_of(ui_cur_mode()));
    int k = 0;
    for(int j = 0; j < nn; j++) if(o[j] == ii) k = j;
    switch(key) {
    case UI_UP: ii = o[(k + nn - 1) % nn]; return true;
    case UI_DOWN: ii = o[(k + 1) % nn]; return true;
    case UI_OK:
        if(V.mesh[ii].has_pos) mark_at(V.mesh[ii].name, V.mesh[ii].lat, V.mesh[ii].lon, now);
        return true;
    case UI_RIGHT: {
        char l[160];
        node_line(ii, now, l, sizeof(l));
        sd_put(SDF_NODES, l);
        ui_emit("UI log node %08lx %s rssi=%d", (unsigned long)V.mesh[ii].id, V.mesh[ii].name, V.mesh[ii].rssi);
        toast(sd_mounted() ? "LOGGED TO SD" : "LOGGED (NO SD)", now);
        return true;
    }
    default: return false;
    }
}

static void info_wd(uint32_t now, bool aps)
{
    const wd_item_t *t = aps ? V.ap : V.dev;
    const unsigned cnt = aps ? V.ap_n : V.dev_n;
    if(ii < 0 || ii >= (int)cnt) { ik = IK_NONE; return; }
    const wd_item_t *e = &t[ii];
    clear();
    char b[40];
    snprintf(b, sizeof(b), "%d", e->rssi);
    header(aps ? "WIFI AP" : "BLE DEV", b);
    snprintf(b, sizeof(b), "%.21s", e->name[0] ? e->name : aps ? "<hidden>" : "no name");
    text(2, 12, b, false);
    smallf(2, 21, "%02X:%02X:%02X:%02X:%02X:%02X", e->a[0], e->a[1], e->a[2], e->a[3], e->a[4], e->a[5]);
    const char *label = nc_label(e->kind);
    if(*label) {
        small(2, 28, label, true);
        if(aps) smallf(67, 21, "CH %u %s", e->ch, e->auth);
    }
    else if(aps) smallf(2, 28, "CH %u  %s", e->ch, e->auth);
    int8_t rh[WD_RH];
    const int nr = e->rh_n < WD_RH ? e->rh_n : WD_RH;
    for(int j = 0; j < nr; j++) rh[j] = e->rh[(e->rh_n - nr + j) % WD_RH];
    hline(2, 70, 50, true);
    if(nr) spark(2, 36, 70, 49, rh, nr, -100, -30);
    smallf(76, 36, "BEST %d", e->best);
    smallf(76, 43, "X%u", e->n);
    const uint32_t s = now_s(now);
    char a1[8], a2[8];
    age_str(a1, sizeof(a1), (s - e->first_s) * 1000u);
    age_str(a2, sizeof(a2), (s - e->last_s) * 1000u);
    smallf(76, 50, "%s/%s", a1, a2);
    if(e->hint) { hints(NULL, NULL, NULL); small(2, 58, "UNVERIFIED HINT   OK LOG", true); }
    else hints(NULL, "LOG", NULL);
}
static bool key_wd(int key, uint32_t now, bool aps)
{
    const wd_item_t *t = aps ? V.ap : V.dev;
    int o[WD_LIST];
    const int n = wd_sorted(t, aps ? V.ap_n : V.dev_n, o, CFG.wd_sort % 3, aps ? 0 : CFG.wd_filter % 3);
    int k = -1;
    for(int j = 0; j < n; j++) if(o[j] == ii) k = j;
    if(k < 0 || !n) return false;
    if(key == UI_UP) { ii = o[(k + n - 1) % n]; return true; }
    if(key == UI_DOWN) { ii = o[(k + 1) % n]; return true; }
    if(key == UI_OK) {
        const wd_item_t *e = &t[ii];
        ui_emit("UI log %s %02x%02x%02x%02x%02x%02x %s rssi=%d", aps ? "ap" : "ble", e->a[0], e->a[1], e->a[2], e->a[3], e->a[4], e->a[5], e->name, e->rssi);
        toast("LOGGED", now);
        return true;
    }
    return false;
}

static void info_wpt(void)
{
    const int n = (int)CFG_WP_N;
    if(ii < 0 || ii >= n) { ik = IK_NONE; return; }
    const cfg_wpt_t *w = &CFG_WP[ii];
    clear();
    char t[32];
    snprintf(t, sizeof(t), "%d/%d", n - ii, n);
    header("WAYPOINT", t);
    text(2, 12, w->name, false);
    smallf(2, 21, "%.6f", e6(w->lat));
    smallf(2, 28, "%.6f", e6(w->lon));
    const int kx = 108, ky = 34, kr = 15;
    if(V.gps_fix) {
        const double d = gps_dist_m(V.lat, V.lon, e6(w->lat), e6(w->lon));
        const double br = gps_bearing(V.lat, V.lon, e6(w->lat), e6(w->lon));
        char ds[12];
        dist_str(ds, sizeof(ds), d);
        int k = 0;
        while(ds[k] && ((ds[k] >= '0' && ds[k] <= '9') || ds[k] == '.')) k++;
        char num[12];
        snprintf(num, sizeof(num), "%.*s", k, ds);
        const int e = big(2, 36, num, NULL, 1.0f);
        small(e + 2, 38, ds + k, true);
        compass(kx, ky, kr, (float)br, true);
        smallf(kx - 7, 51, "%03.0f", br);
    } else {
        text(2, 38, "no fix", false);
        compass(kx, ky, kr, 0, false);
    }
    hints(NULL, NULL, del_arm ? "DEL?" : "DEL");
}
static bool key_wpt(int key, uint32_t now)
{
    const int n = (int)CFG_WP_N;
    if(ii < 0 || ii >= n) return false;
    if(key != UI_RIGHT) del_arm = false;
    if(key == UI_UP) { ii = (ii + 1) % n; return true; }
    if(key == UI_DOWN) { ii = (ii + n - 1) % n; return true; }
    if(key == UI_RIGHT) {
        if(del_arm && fresh(del_t, now, 3000)) {
            cfg_wpt_del((unsigned)ii);
            cfg_mark(CFGD_WPT, now);
            toast("DELETED", now);
            del_arm = false;
            if(!CFG_WP_N) { ik = IK_NONE; return true; }
            if(ii >= (int)CFG_WP_N) ii = (int)CFG_WP_N - 1;
        } else { del_arm = true; del_t = now ? now : 1; toast_notice("RIGHT AGAIN: DELETE", now); }
        return true;
    }
    return key == UI_OK;
}

static void info_naprows(void)
{
    if(ii < 0 || ii >= apps_count()) { ik = IK_NONE; return; }
    row_t r[APP_ROWS_MAX];
    memset(r, 0, sizeof(r));
    const int n = apps_rows(ii);
    const bool run = apps_running() == ii;
    for(int k = 0; k < n && k < APP_ROWS_MAX; k++) {
        snprintf(r[k].label, sizeof(r[k].label), "%.15s", apps_row(ii, k));
        snprintf(r[k].state, sizeof(r[k].state), "%s", run && apps_running_row() == k ? "RUN" : "");
        snprintf(r[k].info, sizeof(r[k].info), "%.29s", run ? apps_doing() : "OK RUNS THIS ROW");
        r[k].ic = &IC_PLAY;
    }
    char title[12];
    snprintf(title, sizeof(title), "%.9s", apps_name(ii));
    list_draw(upper(title), NULL, r, n, &nap_row, &nap_rtop);
}
static bool key_naprows(int key, uint32_t now)
{
    const int n = apps_rows(ii);
    if(!n) return false;
    if(key == UI_UP) { nap_row = (nap_row + n - 1) % n; return true; }
    if(key == UI_DOWN) { nap_row = (nap_row + 1) % n; return true; }
    if(key == UI_OK || key == UI_RIGHT) {
        char c[48], t[24];
        snprintf(c, sizeof(c), "app run %.15s %d", apps_name(ii), nap_row);
        snprintf(t, sizeof(t), "%.20s", apps_row(ii, nap_row));
        ui_run(c);
        toast(t, now);
        return true;
    }
    return false;
}

bool info_draw(uint32_t now)
{
    switch(ik) {
    case IK_SIG: info_sig(now); break;
    case IK_SAVED: info_saved(now); break;
    case IK_SUBFILE: info_subfile(); break;
    case IK_NODE: info_node(now); break;
    case IK_AP: info_wd(now, true); break;
    case IK_DEV: info_wd(now, false); break;
    case IK_WFOUND: if(!watchui_detail(now)) ik = IK_NONE; break;
    case IK_WPT: info_wpt(); break;
    case IK_NAPROWS: info_naprows(); break;
    case IK_DRONE: if(!drui_info_draw(now)) ik = IK_NONE; break;
    case IK_PAGER: case IK_METER: rxui_detail(ik == IK_METER, now); break;
    default: return false;
    }
    return ik != IK_NONE;
}
bool info_key(int key, uint32_t now)
{
    switch(ik) {
    case IK_SIG: return key_sig(key, now);
    case IK_SAVED: return key_saved(key, now);
    case IK_SUBFILE:
        if(replay_page) return replay_key(key);
        if(key == UI_OK || key == UI_RIGHT) { repeat_count = 1; replay_page = true; return true; }
        return false;
    case IK_NODE: return key_node(key, now);
    case IK_AP: return key_wd(key, now, true);
    case IK_DEV: return key_wd(key, now, false);
    case IK_WPT: return key_wpt(key, now);
    case IK_NAPROWS: return key_naprows(key, now);
    case IK_DRONE: return drui_info_key(key, now);
    case IK_PAGER: case IK_METER: return rxui_detail_key(ik == IK_METER, key);
    default: return false;
    }
}

void mode_draw(int md, uint32_t now, bool quiet)
{
    switch(md) {
    case MD_READ: draw_read(now, quiet); break;
    case MD_BURSTS: draw_bursts(); break;
    case MD_ANLZ: draw_survey(now, quiet, "ANALYZER"); break;
    case MD_ANLZ24: draw_survey(now, quiet, "2.4 GHZ"); break;
    case MD_WATCH: draw_watch(now, quiet, "WATCH"); break;
    case MD_SCAN: draw_watch(now, quiet, "SCANNER"); break;
    case MD_SAVED: draw_saved(); break;
    case MD_NODES: case MD_PKTS: case MD_BLE: case MD_ZB: draw_nodes(now, md); break;
    case MD_LINK: draw_link(now); break;
    case MD_DRIVE: draw_wd(); break;
    case MD_APS: draw_wlist(now, true); break;
    case MD_DEVS: draw_wlist(now, false); break;
    case MD_WDWATCH: case MD_WFOUND: watchui_draw(md == MD_WFOUND); break;
    case MD_POS: draw_gps(); break;
    case MD_MAP: mapui_draw(now); break;
    case MD_MAP_HOME: mapui_home_draw(); break;
    case MD_WPTS: draw_wpts(); break;
    case MD_NAP: draw_nap(); break;
    case MD_NAPP: napp_draw(now); break;
    case MD_LOG: draw_log(now, quiet); break;
    case MD_STATUS: draw_status(now); break;
    case MD_POWER: draw_power(); break;
    case MD_STORAGE: draw_storage(); break;
    case MD_DRLIST: case MD_DRRADAR: drui_draw(md, now, quiet); break;
    case MD_PAGERS: case MD_PGSCAN: case MD_METERS: case MD_MSCAN: rxui_draw(md, now); break;
    default: clear(); header(MODES[md].name, NULL); break;
    }
}
bool mode_key(int md, int key, uint32_t now)
{
    switch(md) {
    case MD_PAGERS: case MD_PGSCAN: case MD_METERS: case MD_MSCAN: return rxui_key(md, key, now);
    case MD_READ: return key_read(key, now);
    case MD_BURSTS:
        if(key == UI_RIGHT) { ui_show_mode(MD_READ, now); return true; }
        if(key == UI_OK && !mode_running(md)) { mode_start(md, now); return true; }
        return false;
    case MD_ANLZ: case MD_ANLZ24: return key_survey(md, key, now);
    case MD_WATCH: case MD_SCAN: return key_watch(md, key, now);
    case MD_SAVED: {
        const int files = (int)sub_saved_count();
        const int n = files + (int)CFG_SIG_N;
        if(!n) return key != UI_LEFT;
        if(key == UI_UP) { sv_sel = (sv_sel + n - 1) % n; return true; }
        if(key == UI_DOWN) { sv_sel = (sv_sel + 1) % n; return true; }
        if(key == UI_OK || key == UI_RIGHT) {
            const int i = sv_sel < n ? sv_sel : 0;
            if(i < files) ui_go_info(IK_SUBFILE, i, now);
            else ui_go_info(IK_SAVED, n - 1 - i, now);
            return true;
        }
        return false;
    }
    case MD_NODES: case MD_PKTS: case MD_BLE: case MD_ZB: return key_nodes(md, key, now);
    case MD_LINK: return key_link(key, now);
    case MD_DRIVE:
        if(key == UI_OK) { if(!wd_on()) mode_start(md, now); else ui_show_mode(MD_APS, now); return true; }
        if(key == UI_RIGHT) { ui_screen("map", now); return true; }
        return false;
    case MD_APS: return key_wlist(true, key, now);
    case MD_DEVS: return key_wlist(false, key, now);
    case MD_WDWATCH: case MD_WFOUND: return watchui_key(md == MD_WFOUND, key, now);
    case MD_POS:
        if(key == UI_OK) { mark_here(now); return true; }
        if(key == UI_RIGHT) { ui_show_mode(MD_WPTS, now); return true; }
        return false;
    case MD_MAP: return mapui_key(key, now);
    case MD_MAP_HOME: return mapui_home_key(key, now);
    case MD_WPTS: {
        const int n = (int)CFG_WP_N;
        if(key == UI_OK && !n) { mark_here(now); return true; }
        if(!n) return key != UI_LEFT;
        if(key == UI_UP) { wp_sel = (wp_sel + n - 1) % n; return true; }
        if(key == UI_DOWN) { wp_sel = (wp_sel + 1) % n; return true; }
        if(key == UI_OK || key == UI_RIGHT) { ui_go_info(IK_WPT, n - 1 - (wp_sel < n ? wp_sel : 0), now); return true; }
        return false;
    }
    case MD_NAPP: return false;   /* node_ui.c gave the app the key already */
    case MD_NAP: {
        const int n = apps_count();
        if(!n) return key != UI_LEFT;
        if(key == UI_UP) { nap_sel = (nap_sel + n - 1) % n; return true; }
        if(key == UI_DOWN) { nap_sel = (nap_sel + 1) % n; return true; }
        const int i = nap_sel < n ? nap_sel : 0;
        if((key == UI_OK || key == UI_RIGHT) && apps_native(i)) {
            char c[32];
            snprintf(c, sizeof(c), "app open %s", apps_name(i));
            ui_job(c, now);
            return true;
        }
        if(key == UI_OK || key == UI_RIGHT) { ui_go_info(IK_NAPROWS, i, now); return true; }
        return false;
    }
    case MD_LOG: return key_log(key);
    case MD_DRLIST: case MD_DRRADAR: return drui_key(md, key, now);
    case MD_STATUS: case MD_POWER: case MD_STORAGE:
        if(key == UI_OK) { ui_go_cfg(CP_DEVICE, now); return true; }
        return key == UI_UP || key == UI_DOWN || key == UI_RIGHT;
    default: return false;
    }
}

enum { ASK_NONE, ASK_SUB, ASK_SCAN0, ASK_MESH = ASK_SCAN0 + CFG_SCAN, ASK_PAGER0, ASK_METER = ASK_PAGER0 + PAGER_SCAN_N };
enum { PG_PLAN, PG_RATE, PG_POL, PG_CH0 };
enum { MT_MODE, MT_CENTER };
static bool rx_cfg_changed;
static int ask_for;
static void ask_freq(int what, uint32_t hz, const char *app)
{
    ask_for = what;
    pad_ask(PAD_FREQ, app);
    pad_dial_put(PAD_FREQ, (hz ? hz : 433920000u) / 1e6);
}
static int preset_step(uint32_t hz, int dir, bool allow_off)
{
    const int n = CFG.n_presets;
    if(!n) return -1;
    if(dir > 0) {
        for(int i = 0; i < n; i++) if(CFG.presets[i] > hz) return i;
        return allow_off ? -2 : 0;
    }
    for(int i = n - 1; i >= 0; i--) if(CFG.presets[i] < hz && hz) return i;
    return allow_off && hz ? -2 : n - 1;
}
static void fmt_mhz(char *b, size_t n, uint32_t hz) { snprintf(b, n, "%.3f", hz / 1e6); }

static bool clear_arm;
static uint32_t clear_t;
static int fan_pending = -1;
/* BUTTONS: the page edits a draft. The keys keep their old jobs (and the
 * draft is not saved) until OK, so stepping A or ALT to a new job never
 * turns the key you are pressing into something else mid-edit. Leaving the
 * page without OK drops the draft. */
static uint8_t key_draft[CFG_KEYS];
static bool key_draft_on;
static void key_draft_start(void)
{
    if(key_draft_on) return;
    memcpy(key_draft, CFG.keymap, sizeof(key_draft));
    key_draft_on = true;
}
static bool key_draft_pending(int i) { return key_draft_on && key_draft[i] != CFG.keymap[i]; }
/* PINS: a draft as on BUTTONS. LEFT / RIGHT walk a role through the pins it
 * may take (pins_next: no board pin, no strap, no pin another role has); OK
 * checks the whole map (I2C pairs, buses) and sets it. */
static int8_t pin_draft[PR_N];
static bool pin_draft_on;
static char pin_why[PINS_ERR_MAX];
static void pin_draft_start(void)
{
    if(pin_draft_on) return;
    memcpy(pin_draft, pins_map(), sizeof(pin_draft));
    pin_draft_on = true;
}
static bool pin_pending(int r) { return pin_draft_on && pin_draft[r] != pins_map()[r]; }
static bool uf2_arm;
static uint32_t uf2_t;
static const char *const KFN[KF_N] = {"NONE", "UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK", "CONFIG", "STOP", "HOME", "MENU", "SCRN OFF"};

const char *cfgpage_title(int page)
{
    static const char *const T[CP_N] = {"SUB-GHZ", "MESH", "2.4 GHZ", "WARDRIVE", "GPS", "REMOTE", "DEVICE", "DESKTOP", "BUTTONS", "DRONES", "PINS", "PAGERS", "METERS"};
    return page >= 0 && page < CP_N ? T[page] : "CONFIG";
}

enum { DEV_SOUND_TYPE = 8, DEV_VOLUME, DEV_QUIET, DEV_CLICKS, DEV_TEST };

#define ROW(lbl, kd, idv, hnt) do { r[n].label = (lbl); r[n].kind = (kd); r[n].id = (idv); r[n].hint = (hnt); r[n].val[0] = 0; r[n].pending = false; n++; } while(0)
#define VAL(...) snprintf(r[n - 1].val, sizeof(r[n - 1].val), __VA_ARGS__)
int cfgpage_rows(int page, crow_t *r)
{
    int n = 0;
    switch(page) {
    case CP_PAGERS: {
        static const char *const channel[PAGER_SCAN_N] = {"SCAN 1", "SCAN 2", "SCAN 3", "SCAN 4"};
        ROW("PLAN", RK_VAL, PG_PLAN, "POCSAG CHANNELS"); VAL("%s", pager_plan_label());
        ROW("RATE", RK_VAL, PG_RATE, "POCSAG BITS PER SECOND"); VAL("%s", upper(PAGER_BAUD[CFG.pager_rate % 4]));
        ROW("POLARITY", RK_VAL, PG_POL, "FSK SYNC POLARITY"); VAL("%s", upper(PAGER_POL[CFG.pager_polarity % 3]));
        if(CFG.pager_plan == PAGER_LIST || CFG.pager_plan == PAGER_US_LIST) for(int i = 0; i < PAGER_SCAN_N; i++) {
            ROW(channel[i], RK_DIAL, PG_CH0 + i, "< > CHANNELS  OK: DIAL MHZ");
            if(CFG.pager_hz[i]) VAL("%.4f", CFG.pager_hz[i] / 1e6); else VAL("OFF");
        }
        break;
    }
    case CP_METERS:
        ROW("BAND", RK_VAL, MT_MODE, "902-928 MHZ ERT"); VAL("%s", CFG.meter_band == METER_HOP ? "HOP" : "CENTER");
        if(CFG.meter_band == METER_FIXED) {
            ROW("CENTER MHZ", RK_DIAL, MT_CENTER, "< > 1 MHZ  OK: DIAL MHZ");
            VAL("%.4f", CFG.meter_hz / 1e6);
        }
        break;
    case CP_SUB: {
        static const char *const SL[CFG_SCAN] = {"SCAN 1", "SCAN 2", "SCAN 3", "SCAN 4", "SCAN 5", "SCAN 6"};
        ROW("FREQ", RK_DIAL, 0, "< > PRESETS  OK: DIAL ANY"); fmt_mhz(r[n - 1].val, sizeof(r[n - 1].val), CFG.sub_hz);
        ROW("SPAN", RK_VAL, 1, "ANALYZER BAND"); VAL("%s", SPANS[CFG.sub_span % N_SPANS].name);
        ROW("THRESH", RK_VAL, 2, "READ: BURST OVER THE FLOOR"); VAL("%u DB", CFG.sub_thr);
        ROW("WATCH THR", RK_VAL, 3, "WATCH + SCANNER KEY-UP LEVEL"); VAL("%u DB", CFG.sub_wthr);
        ROW("WINDOW", RK_VAL, 4, "WATCH BANDWIDTH, AUTO BY BAND");
        if(WIN[CFG.sub_win % 6] > 0) VAL("%gK", (double)WIN[CFG.sub_win % 6]); else VAL("AUTO");
        ROW("GAIN", RK_VAL, 5, "LNA GAIN STEP, AUTO BY BAND");
        if(GAIN[CFG.sub_gain % sizeof(GAIN)]) VAL("%u", GAIN[CFG.sub_gain % sizeof(GAIN)]); else VAL("AUTO");
        ROW("RATE", RK_VAL, 6, "SAMPLES A SECOND, READ + SWEEP"); VAL("%uK", RATE[CFG.sub_rate % 3]);
        ROW("SCAN LOCK", RK_VAL, 7, "SCANNER JUMPS TO READ ON KEY-UP"); VAL("%s", CFG.sub_lock ? "ON" : "OFF");
        for(int i = 0; i < CFG_SCAN; i++) {
            ROW(SL[i], RK_DIAL, (uint8_t)(8 + i), "< > PRESETS OR OFF  OK: DIAL");
            if(CFG.scan_hz[i]) fmt_mhz(r[n - 1].val, sizeof(r[n - 1].val), CFG.scan_hz[i]); else VAL("OFF");
        }
        const bool have = cfg_preset_find(CFG.sub_hz) >= 0;
        ROW(have ? "DROP PRESET" : "SAVE PRESET", RK_ACT, 14, have ? "TAKE FREQ OFF THE PRESETS" : "ADD FREQ TO THE PRESETS");
        ROW("CLEAR HEARD", RK_CONFIRM, 16, "EMPTY THE READ LIST");
        if(clear_arm) { VAL("SURE?"); r[n - 1].pending = true; }
        ROW("EXPORT", RK_ACT, 17, "READ LIST TO SD HEARD.CSV");
        break;
    }
    case CP_MESH: {
        const int p = mesh_p();
        ROW("PRESET", RK_VAL, 0, "MESHTASTIC, MESHCORE, Z-WAVE"); VAL("%.12s", upper(mesh_preset_name(p)));
        ROW("FREQ", RK_DIAL, 1, "< > 125 KHZ  OK: DIAL");
        if(CFG.mesh_hz) fmt_mhz(r[n - 1].val, sizeof(r[n - 1].val), CFG.mesh_hz); else VAL("DEFAULT");
        static const char *const SO[3] = {"NEWEST", "STRONG", "NAME"};
        ROW("SORT", RK_VAL, 2, "NODE LIST ORDER"); VAL("%s", SO[CFG.mesh_sort % 3]);
        ROW("EXPORT", RK_ACT, 3, "NODES TO SD NODES.CSV");
        break;
    }
    case CP_24: {
        ROW("BLE CH", RK_VAL, 0, "ADVERTISING CHANNEL"); VAL("%d", 37 + CFG.ble_ch % 3);
        ROW("ZIGBEE CH", RK_VAL, 1, "802.15.4 CHANNEL"); VAL("%d %.0f", 11 + CFG.zb_ch % 16, zb_hz() / 1e6);
        ROW("SPAN", RK_VAL, 2, "ANALYZER BAND"); VAL("%s", SPANS24[CFG.s24_span % N_SPANS24].name);
        static const char *const SO[3] = {"NEWEST", "STRONG", "NAME"};
        ROW("SORT", RK_VAL, 3, "DEVICE LIST ORDER"); VAL("%s", SO[(CFG.s24_sort ? CFG.s24_sort : 1) % 3]);
        break;
    }
    case CP_WD: {
        static const char *const SO[3] = {"STRONG", "NEW", "GONE"};
        static const char *const FI[3] = {"ALL", "TRACKERS", "NAMED"};
        ROW("SCANNER", RK_VAL, 0, "WIFI + BLE, LOGS WIGLE TO SD"); VAL("%s", wd_on() ? "ON" : "OFF");
        ROW("SORT", RK_VAL, 1, "STRONG, NEWEST, LONGEST GONE"); VAL("%s", SO[CFG.wd_sort % 3]);
        ROW("BLE FILTER", RK_VAL, 2, "WHICH BLE DEVICES TO LIST"); VAL("%s", FI[CFG.wd_filter % 3]);
        const unsigned f = cfg_watch();
        ROW("FLOCK ALERT", RK_VAL, 3, "FLOCK CAMERA OR ACCESSORY"); VAL("%s", f & WATCH_FLOCK ? "ON" : "OFF");
        ROW("POLICE ALERT", RK_VAL, 4, "BODYCAM OR POLICE GEAR"); VAL("%s", f & WATCH_POLICE ? "ON" : "OFF");
        ROW("TRACKER ALERT", RK_VAL, 5, "TRACKER STAYS WITH YOU"); VAL("%s", f & WATCH_FOLLOW ? "ON" : "OFF");
        ROW("QUIET MODE", RK_VAL, 6, "LED PATTERNS WITHOUT BUZZ"); VAL("%s", f & WATCH_QUIET ? "ON" : "OFF");
        break;
    }
    case CP_DRONE: n = drui_cfg_rows(r, n); break;
    case CP_GPS: {
        ROW("TRACK LOG", RK_VAL, 0, "POSITION TO SD TRACK.CSV");
        if(TRACK_S[CFG.gps_track % 4]) VAL("%uS", TRACK_S[CFG.gps_track % 4]); else VAL("OFF");
        ROW("UNITS", RK_VAL, 1, "DISTANCE AND SPEED"); VAL("%s", CFG.gps_units ? "IMPERIAL" : "METRIC");
        ROW("MARK HERE", RK_ACT, 2, "WAYPOINT AT THIS SPOT");
        ROW("CLEAR WPTS", RK_CONFIRM, 3, "DELETE ALL WAYPOINTS");
        if(clear_arm) { VAL("SURE?"); r[n - 1].pending = true; }
        ROW("EXPORT", RK_ACT, 4, "WAYPOINTS TO SD");
        break;
    }
    case CP_PAD: {
        ROW("USB + P4", RK_VAL, 0, "PD LINES ON USB AND BLE"); VAL("%s", PAD.to & PAD_TO_LINE ? "ON" : "OFF");
        ROW("BLUETOOTH", RK_VAL, 1, "A BLUETOOTH MOUSE");
        VAL("%s", !(PAD.to & PAD_TO_HID) ? "OFF" : PAD.hid == 2 ? "LINKED" : "WAITING");
        ROW("RADIO", RK_VAL, 2, "KEYED LR2021 FRAMES"); VAL("%s", PAD.to & PAD_TO_RADIO ? "ON" : "OFF");
        ROW("WIFI", RK_VAL, 3, "UDP ON THE S3 WIFI");
        VAL("%s", PAD.to & PAD_TO_WIFI ? "ON" : padwifi_ready() ? "OFF" : padwifi_active() ? "JOINING" : "NO NET");
        ROW("SPEED", RK_VAL, 4, "MOUSE PX/S AT FULL LEAN"); VAL("%lu", (unsigned long)PAD.speed);
        ROW("PAIR RADIO", RK_ACT, 5, "NEW KEY FOR THE RADIO LINK"); VAL("%s", padrf_paired() ? "YES" : "NO");
        break;
    }
    case CP_DEVICE: {
        static const char *const BR[4] = {"LOW", "MID", "HIGH", "MAX"};
        ROW("BRIGHTNESS", RK_VAL, 0, "THIS SCREEN"); VAL("%s", BR[CFG.bright % 4]);
        ROW("LED", RK_VAL, 1, "RF: BLINKS ON ACTIVITY"); VAL("%s", hw_led_name(hw_led_mode()));
        const int fm = fan_pending >= 0 ? fan_pending : hw_fan_mode();
        ROW("FAN", RK_CONFIRM, 2, "AUTO: ON WHILE THE PA IS HOT"); VAL("%s", hw_fan_name(fm));
        r[n - 1].pending = fan_pending >= 0 && fan_pending != hw_fan_mode();
        ROW("STICK", RK_VAL, 3, "HOW FAR IT LEANS TO STEP"); VAL("%s", keys_sens_name(keys_sens()));
        ROW("LIVE VIEW", RK_VAL, 4, "DRAW DURING SUB-GHZ JOBS"); VAL("%s", ui_live() ? "ON" : "OFF");
        const int sd = sd_state();
        ROW("SD LOG", RK_VAL, 5, "EVERY LINE TO THE CARD");
        VAL("%s", sd == SD_LOGGING ? "ON" : sd == SD_OFF ? "OFF" : sd == SD_NONE ? "NO CARD" : "ERROR");
        ROW("BOOT TO", RK_VAL, 6, "WHERE THE NODE STARTS"); VAL("%s", CFG.boot_to ? "DESKTOP" : "LAST APP");
        const int us = uf2_state();
        ROW("UF2 MODE", RK_CONFIRM, 7, us == UF2_READY ? "OK: REBOOT TO THE UF2 DRIVE" : us == UF2_EMPTY ? "TINYUF2 NOT INSTALLED: UF2.MD" : "OLD LAYOUT: FLASH FULL IMAGE");
        if(uf2_arm) { VAL("SURE?"); r[n - 1].pending = true; } else VAL("%s", uf2_state_name(us));
        const unsigned sound = cfg_sound();
        ROW("SOUND TYPE", RK_VAL, DEV_SOUND_TYPE, "PASSIVE TONES / ACTIVE DC");
        VAL("%s", sound & SOUND_ACTIVE ? "ACTIVE" : "PASSIVE");
        ROW("VOLUME", RK_VAL, DEV_VOLUME, "PWM DUTY / ACTIVE ON-OFF");
        if((sound & SOUND_ACTIVE) && (sound & SOUND_VOLUME)) { VAL("ON"); }
        else if(sound & SOUND_VOLUME) { VAL("%u%%", sound_duty(sound) / 10); }
        else { VAL("OFF"); }
        ROW("QUIET MODE", RK_VAL, DEV_QUIET, "LED ONLY, ALL APPS");
        VAL("%s", cfg_watch() & WATCH_QUIET ? "ON" : "OFF");
        ROW("JOB CLICKS", RK_VAL, DEV_CLICKS, "PLAY AT START AND STOP");
        VAL("%s", sound & SOUND_CLICKS ? "ON" : "OFF");
        ROW("TEST TONE", RK_ACT, DEV_TEST, "OK PLAYS ON THE BUZZER PIN");
        const int buzzer = pins_get(PR_BUZZER);
        if(buzzer < 0) { VAL("NO PIN"); } else { VAL("IO%d", buzzer); }
        break;
    }
    case CP_DESK: {
        static const char *const FL[CFG_FAVS] = {"SHORTCUT 1", "SHORTCUT 2", "SHORTCUT 3", "SHORTCUT 4"};
        for(int i = 0; i < CFG_FAVS; i++) {
            const int f = CFG.fav[i];
            ROW(FL[i], RK_VAL, (uint8_t)i, f && f <= MD_N ? APPS_DEF[MODES[f - 1].app].name : "ON THE DESKTOP BAR");
            if(f && f <= MD_N) VAL("%s", MODES[f - 1].fav); else VAL("NONE");
        }
        break;
    }
    case CP_KEYS: {
        static const char *const KL[CFG_KEYS] = {"X", "B", "A", "Y", "ALT", "ALT HOLD", "MENU", "MENU HOLD", "STICK HOLD"};
        for(int i = 0; i < CFG_KEYS; i++) {
            ROW(KL[i], RK_CONFIRM, (uint8_t)i, "STICK + BOOT KEY ALWAYS WORK");
            VAL("%s", KFN[(key_draft_on ? key_draft[i] : CFG.keymap[i]) % KF_N]);
            r[n - 1].pending = key_draft_pending(i);
        }
        ROW("RESET KEYS", RK_ACT, 20, "BACK TO THE DEFAULTS");
        break;
    }
    case CP_PINS: {
        static char hint[PR_N][PINS_ERR_MAX + 8];
        const int8_t *m = pin_draft_on ? pin_draft : pins_map();
        for(int i = 0; i < PR_N; i++) {
            const int p = m[i];
            if(pin_why[0]) snprintf(hint[i], sizeof(hint[i]), "!%s", pin_why);
            else if(p >= 0) snprintf(hint[i], sizeof(hint[i]), "P5-%d  %s", pins_p5(p), PIN_ROLES[i].hint);
            else snprintf(hint[i], sizeof(hint[i]), "%s", PIN_ROLES[i].hint);
            ROW(PIN_ROLES[i].label, RK_CONFIRM, (uint8_t)i, hint[i]);
            pins_pin_str(p, r[n - 1].val, sizeof(r[n - 1].val));
            r[n - 1].pending = pin_pending(i);
        }
        ROW("DEFAULTS", RK_ACT, 40, "THE TK21 WIRING (JOYSTICK.MD)");
        break;
    }
    default: break;
    }
    return n;
}
#undef ROW
#undef VAL

static void cyc(uint8_t *v, int n, int dir) { *v = (uint8_t)(((int)*v % n + n + dir) % n); }

void cfgpage_change(int page, int id, int dir, uint32_t now)
{
    if(!(page == CP_SUB && id == 16) && !(page == CP_GPS && id == 3)) clear_arm = false;
    uf2_arm = false;
    switch(page) {
    case CP_PAGERS:
        if(id == PG_PLAN) cyc(&CFG.pager_plan, PAGER_PLAN_COUNT, dir);
        else if(id == PG_RATE) cyc(&CFG.pager_rate, 4, dir);
        else if(id == PG_POL) cyc(&CFG.pager_polarity, 3, dir);
        else {
            uint32_t *hz = &CFG.pager_hz[id - PG_CH0];
            int k = -1;
            for(int i = 0; i < PAGER_PLAN_N; i++) if(pager_us_hz[i] == *hz) k = i;
            if(*hz == PAGER_VHF_HZ) k = PAGER_PLAN_N;
            k = (k + 1 + dir + PAGER_PLAN_N + 2) % (PAGER_PLAN_N + 2);
            *hz = k == PAGER_PLAN_N + 1 ? PAGER_VHF_HZ : k ? pager_us_hz[k - 1] : 0;
        }
        rx_cfg_changed = true;
        break;
    case CP_METERS:
        if(id == MT_MODE) CFG.meter_band = CFG.meter_band == METER_HOP ? METER_FIXED : METER_HOP;
        else {
            int32_t hz = (int32_t)CFG.meter_hz + dir * 1000000;
            CFG.meter_hz = hz > 928000000 ? 902000000u : hz < 902000000 ? 928000000u : (uint32_t)hz;
        }
        rx_cfg_changed = true;
        break;
    case CP_SUB:
        if(id == 0) { const int i = preset_step(CFG.sub_hz, dir, false); if(i >= 0) CFG.sub_hz = CFG.presets[i]; }
        else if(id == 1) cyc(&CFG.sub_span, N_SPANS, dir);
        else if(id == 2) CFG.sub_thr = (uint8_t)(CFG.sub_thr + dir < 3 ? 15 : CFG.sub_thr + dir > 15 ? 3 : CFG.sub_thr + dir);
        else if(id == 3) CFG.sub_wthr = (uint8_t)(CFG.sub_wthr + dir < 4 ? 20 : CFG.sub_wthr + dir > 20 ? 4 : CFG.sub_wthr + dir);
        else if(id == 4) cyc(&CFG.sub_win, 6, dir);
        else if(id == 5) cyc(&CFG.sub_gain, (int)sizeof(GAIN), dir);
        else if(id == 6) cyc(&CFG.sub_rate, 3, dir);
        else if(id == 7) CFG.sub_lock = !CFG.sub_lock;
        else if(id >= 8 && id < 8 + CFG_SCAN) {
            const int i = preset_step(CFG.scan_hz[id - 8], dir, true);
            CFG.scan_hz[id - 8] = i == -2 ? 0 : i >= 0 ? CFG.presets[i] : CFG.scan_hz[id - 8];
        } else if(id == 16) { clear_arm = false; return; }
        break;
    case CP_MESH:
        if(id == 0) {
            int p = mesh_p();
            const int np = mesh_presets();
            for(int k = 0; k < np; k++) { p = (p + dir + np) % np; if(mesh_kind(p, 'L')) break; }
            CFG.mesh_preset = (uint8_t)p;
            CFG.mesh_hz = 0;
        } else if(id == 1) {
            const uint32_t base = CFG.mesh_hz ? CFG.mesh_hz : mesh_preset_hz(mesh_p());
            CFG.mesh_hz = base + (uint32_t)(dir * 125000);
            if(CFG.mesh_hz == mesh_preset_hz(mesh_p())) CFG.mesh_hz = 0;
        } else if(id == 2) cyc(&CFG.mesh_sort, 3, dir);
        break;
    case CP_24:
        if(id == 0) cyc(&CFG.ble_ch, 3, dir);
        else if(id == 1) cyc(&CFG.zb_ch, 16, dir);
        else if(id == 2) cyc(&CFG.s24_span, N_SPANS24, dir);
        else if(id == 3) { if(!CFG.s24_sort) CFG.s24_sort = 1; cyc(&CFG.s24_sort, 3, dir); }
        break;
    case CP_WD:
        if(id == 0) { ui_job(wd_on() ? "wd off" : "wd on", now); return; }
        if(id == 1) cyc(&CFG.wd_sort, 3, dir);
        else if(id == 2) cyc(&CFG.wd_filter, 3, dir);
        else if(id >= 3 && id <= 6) { cfg_watch_toggle(1u << (id - 3), now); return; }
        break;
    case CP_DRONE: drui_cfg_change(id, dir); break;
    case CP_GPS:
        if(id == 0) cyc(&CFG.gps_track, 4, dir);
        else if(id == 1) CFG.gps_units = !CFG.gps_units;
        else if(id == 3) { clear_arm = false; return; }
        break;
    case CP_PAD: {
        static const char *const W2[4] = {"line", "hid", "radio", "wifi"};
        static const unsigned B[4] = {PAD_TO_LINE, PAD_TO_HID, PAD_TO_RADIO, PAD_TO_WIFI};
        char c[32];
        if(id <= 3) {
            if(id == 3 && !(PAD.to & PAD_TO_WIFI) && !padwifi_ready()) { toast(padwifi_active() ? "JOINING WIFI" : "PAD WIFI JOIN ON USB", now); return; }
            snprintf(c, sizeof(c), "pad to %c%s", PAD.to & B[id] ? '-' : '+', W2[id]);
            ui_run(c);
        } else if(id == 4) {
            static const unsigned SP[] = {400, 700, 1000, 1400, 2000, 3000, 4500};
            int k = 0;
            for(int i = 0; i < 7; i++) if(SP[i] <= PAD.speed) k = i;
            k = (k + dir + 7) % 7;
            snprintf(c, sizeof(c), "pad speed %u", SP[k]);
            ui_run(c);
        }
        return;
    }
    case CP_DEVICE:
        if(id == 0) { cyc(&CFG.bright, 4, dir); oled_contrast(oled_bright_level(CFG.bright)); }
        else if(id == 1) hw_set_led((hw_led_mode() + dir + 3) % 3);
        else if(id == 2) { const int f = fan_pending >= 0 ? fan_pending : hw_fan_mode(); fan_pending = (f + dir + 3) % 3; return; }
        else if(id == 3) keys_set_sens((keys_sens() + dir + 3) % 3);
        else if(id == 4) { ui_run(ui_live() ? "hold" : "live"); return; }
        else if(id == 5) {
            const int sd = sd_state();
            if(sd == SD_NONE || sd == SD_FAULT) { toast(sd == SD_NONE ? "NO SD CARD" : "SD CARD ERROR", now); return; }
            ui_run(sd == SD_LOGGING ? "sd off" : "sd on");
            return;
        } else if(id == 6) CFG.boot_to = !CFG.boot_to;
        else if(id == 7) return;
        else if(id >= DEV_SOUND_TYPE && id <= DEV_CLICKS) {
            const unsigned sound = cfg_sound();
            if(id == DEV_SOUND_TYPE) cfg_sound_set(sound ^ SOUND_ACTIVE, now);
            else if(id == DEV_CLICKS) cfg_sound_set(sound ^ SOUND_CLICKS, now);
            else if(id == DEV_QUIET) cfg_watch_toggle(WATCH_QUIET, now);
            else {
                const unsigned volume = sound & SOUND_ACTIVE ?
                    ((sound & SOUND_VOLUME) ? 0 : SOUND_DEFAULT) : ((sound + dir) & SOUND_VOLUME);
                cfg_sound_set((sound & ~SOUND_VOLUME) | volume, now);
            }
            return;
        }
        break;
    case CP_DESK: {
        uint8_t f = CFG.fav[id];
        for(int k = 0; k <= MD_N; k++) {
            f = (uint8_t)((f + dir + MD_N + 1) % (MD_N + 1));
            if(!f || MODES[f - 1].kind != MK_ORDER) break;
        }
        CFG.fav[id] = f;
        break;
    }
    case CP_KEYS:
        if(id < CFG_KEYS) { key_draft_start(); cyc(&key_draft[id], KF_N, dir); }
        return;   /* a draft: OK sets it */
    case CP_PINS:
        if(id < PR_N) { pin_draft_start(); pin_draft[id] = (int8_t)pins_next(pin_draft, id, dir); pin_why[0] = 0; }
        return;   /* a draft: OK sets it */
    default: return;
    }
    cfg_mark(CFGD_MAIN, now);
}

static void export_heard(uint32_t now)
{
    int o[SIG_MAX];
    const int n = sig_sorted(o);
    for(int k = 0; k < n; k++) {
        const typeof(V.sig[0]) *g = &V.sig[o[k]];
        char l[160];
        snprintf(l, sizeof(l), "%s,%lu,%s,%u,%u,%d,%d,%u,%lu,%lu,%.6f,%.6f", stamp(), (unsigned long)g->hz, cen_mod_name(g->mod), g->baud, g->dev, g->db,
                 g->snr, g->n, (unsigned long)((now - g->first_ms) / 1000u), (unsigned long)((now - g->last_ms) / 1000u), e6(g->lat), e6(g->lon));
        sd_put(SDF_HEARD, l);
    }
    char t[24];
    if(sd_mounted()) snprintf(t, sizeof(t), "%d TO SD", n); else snprintf(t, sizeof(t), "NO SD CARD");
    toast(t, now);
}

void cfgpage_ok(int page, int id, uint32_t now)
{
    char t[24];
    switch(page) {
    case CP_PAGERS:
        if(id >= PG_CH0 && id < PG_CH0 + PAGER_SCAN_N) {
            const uint32_t hz = CFG.pager_hz[id - PG_CH0];
            ask_freq(ASK_PAGER0 + id - PG_CH0, hz ? hz : pager_us_hz[0], "PAGERS");
        }
        break;
    case CP_METERS:
        if(id == MT_CENTER) ask_freq(ASK_METER, CFG.meter_hz, "METERS");
        break;
    case CP_SUB:
        if(id == 0) ask_freq(ASK_SUB, CFG.sub_hz, "SUB-GHZ");
        else if(id >= 8 && id < 8 + CFG_SCAN) ask_freq(ASK_SCAN0 + id - 8, CFG.scan_hz[id - 8] ? CFG.scan_hz[id - 8] : CFG.sub_hz, "SCANNER");
        else if(id == 14) {
            if(cfg_preset_find(CFG.sub_hz) >= 0) { cfg_preset_del(CFG.sub_hz); toast("PRESET DROPPED", now); }
            else if(cfg_preset_add(CFG.sub_hz)) toast("PRESET SAVED", now);
            else toast("PRESETS FULL", now);
            cfg_mark(CFGD_MAIN, now);
        } else if(id == 16) {
            if(clear_arm && fresh(clear_t, now, 4000)) { V.sig_clear = 1; clear_arm = false; toast("LIST CLEARED", now); }
            else { clear_arm = true; clear_t = now ? now : 1; }
        } else if(id == 17) export_heard(now);
        break;
    case CP_MESH:
        if(id == 1) ask_freq(ASK_MESH, CFG.mesh_hz ? CFG.mesh_hz : mesh_preset_hz(mesh_p()), "MESH");
        else if(id == 3) {
            int k = 0;
            for(unsigned i = 0; i < V.mesh_n && i < MESH_MAX; i++, k++) {
                char l[160];
                node_line((int)i, now, l, sizeof(l));
                sd_put(SDF_NODES, l);
            }
            if(sd_mounted()) snprintf(t, sizeof(t), "%d TO SD", k); else snprintf(t, sizeof(t), "NO SD CARD");
            toast(t, now);
        }
        break;
    case CP_GPS:
        if(id == 2) mark_here(now);
        else if(id == 3) {
            if(clear_arm && fresh(clear_t, now, 4000)) {
                while(CFG_WP_N) cfg_wpt_del(0);
                cfg_mark(CFGD_WPT, now);
                clear_arm = false;
                toast("WAYPOINTS GONE", now);
            } else { clear_arm = true; clear_t = now ? now : 1; }
        } else if(id == 4) {
            for(unsigned i = 0; i < CFG_WP_N; i++) {
                char l[96];
                snprintf(l, sizeof(l), "%s,%s,%.6f,%.6f", stamp(), CFG_WP[i].name, e6(CFG_WP[i].lat), e6(CFG_WP[i].lon));
                sd_put(SDF_WPT, l);
            }
            if(sd_mounted()) snprintf(t, sizeof(t), "%u TO SD", CFG_WP_N); else snprintf(t, sizeof(t), "NO SD CARD");
            toast(t, now);
        }
        break;
    case CP_PAD:
        if(id == 5) ui_run("pad pair");
        else cfgpage_change(page, id, 1, now);
        break;
    case CP_DEVICE:
        if(id == 2 && fan_pending >= 0) {
            if(fan_pending != hw_fan_mode()) {
                hw_set_fan(fan_pending);
                snprintf(t, sizeof(t), "FAN %s", hw_fan_name(hw_fan_mode()));
                toast(t, now);
            }
            fan_pending = -1;
        } else if(id == 7) {
            const int us = uf2_state();
            if(us != UF2_READY) { toast(us == UF2_EMPTY ? "NO TINYUF2 YET" : "OLD FLASH LAYOUT", now); uf2_arm = false; }
            else if(uf2_arm && fresh(uf2_t, now, 4000)) { uf2_arm = false; ui_run("uf2"); toast("UF2 MODE", now); }
            else { uf2_arm = true; uf2_t = now ? now : 1; }
        } else if(id == DEV_TEST) {
            const char *reason = hw_sound_test();
            toast(reason ? reason : "TEST TONE", now);
        } else if(id != 2) cfgpage_change(page, id, 1, now);
        break;
    case CP_KEYS:
        if(id == 20) { key_draft_on = false; cfg_keys_default(); cfg_mark(CFGD_MAIN, now); toast("KEYS RESET", now); }
        else if(id < CFG_KEYS && key_draft_on) {
            int k = 0;
            for(int i = 0; i < CFG_KEYS; i++) k += key_draft_pending(i);
            if(k) {
                memcpy(CFG.keymap, key_draft, sizeof(CFG.keymap));
                cfg_mark(CFGD_MAIN, now);
                snprintf(t, sizeof(t), k == 1 ? "KEY SET" : "%d KEYS SET", k);
                toast(t, now);
            }
            key_draft_on = false;
        }
        break;
    case CP_PINS:
        if(id == 40) {
            int8_t d[PR_N];
            pins_defaults(d);
            pin_draft_on = false;
            pin_why[0] = 0;
            if(!pins_set_map(d, pin_why, sizeof(pin_why))) toast(pins_i2c_changed() ? "RESET, I2C AT BOOT" : "PINS RESET", now);
        } else if(id < PR_N && pin_draft_on) {
            int k = 0;
            for(int i = 0; i < PR_N; i++) k += pin_pending(i);
            if(!k) { pin_draft_on = false; break; }
            if(pins_set_map(pin_draft, pin_why, sizeof(pin_why))) { toast("NOT SET, SEE BELOW", now); break; }
            pin_draft_on = false;
            if(pins_i2c_changed()) snprintf(t, sizeof(t), "SET, I2C AT BOOT");
            else snprintf(t, sizeof(t), k == 1 ? "PIN SET" : "%d PINS SET", k);
            toast(t, now);
        }
        break;
    case CP_DRONE:
        if(id == 4) drui_cfg_ok(id, now);
        else cfgpage_change(page, id, 1, now);
        break;
    default: break;
    }
}

void cfgpage_leave(int page, uint32_t now)
{
    clear_arm = false;
    fan_pending = -1;
    if(page == CP_KEYS && key_draft_on) {
        bool any = false;
        for(int i = 0; i < CFG_KEYS; i++) any |= key_draft_pending(i);
        if(any) toast_notice("KEYS NOT SET", now);
    }
    key_draft_on = false;
    if(page == CP_PINS && pin_draft_on) {
        bool any = false;
        for(int i = 0; i < PR_N; i++) any |= pin_pending(i);
        if(any) toast_notice("PINS NOT SET", now);
    }
    pin_draft_on = false;
    pin_why[0] = 0;
    uf2_arm = false;
    const job_kind j = job_current();
    if(page == CP_PAGERS || page == CP_METERS) {
        if(rx_cfg_changed && page == CP_PAGERS && j == JOB_PAGERS) {
            char cmd[NODE_LINE_MAX];
            const int md = receive_tune(false).scan ? MD_PGSCAN : MD_PAGERS;
            if(build_cmd(md, cmd, sizeof(cmd))) mode_apply(md, now);
            else { ui_run("stop"); toast("SCAN LIST EMPTY", now); }
        } else if(rx_cfg_changed && page == CP_METERS && j == JOB_METERS) mode_apply(MD_METERS, now);
        rx_cfg_changed = false;
    }
    if(j == JOB_IDLE) return;
    if(page == CP_SUB && !job_24()) {
        if(j == JOB_CENSUS) mode_apply(MD_READ, now);
        else if(j == JOB_SURVEY) mode_apply(MD_ANLZ, now);
        else if(j == JOB_WATCH) mode_apply(V.w_n > 1 ? MD_SCAN : MD_WATCH, now);
    } else if(page == CP_MESH && j == JOB_MESH && mesh_kind(V.mesh_preset, 'L')) mode_apply(MD_NODES, now);
    else if(page == CP_24) {
        if(j == JOB_MESH && mesh_kind(V.mesh_preset, 'B')) mode_apply(MD_BLE, now);
        else if(j == JOB_MESH && mesh_kind(V.mesh_preset, 'Z')) mode_apply(MD_ZB, now);
        else if(j == JOB_SURVEY && job_24()) mode_apply(MD_ANLZ24, now);
    }
}

static void ask_tick(uint32_t now)
{
    if(!ask_for) return;
    const int st = pad_ask_state();
    if(st == 1) return;
    if(st == 2) {
        if(ask_for >= ASK_PAGER0) {
            const uint32_t hz = (uint32_t)(PAD.val[PAD_FREQ] + 0.5);
            const bool meter = ask_for == ASK_METER;
            if(meter ? hz >= 902000000u && hz <= 928000000u : pager_hz_ok(hz)) {
                uint32_t *target = meter ? &CFG.meter_hz : &CFG.pager_hz[ask_for - ASK_PAGER0];
                if(*target != hz) { *target = hz; rx_cfg_changed = true; cfg_mark(CFGD_MAIN, now); }
            } else toast(meter ? "OUTSIDE 902-928 MHZ" : "OUTSIDE 150-960 MHZ", now);
            pad_ask_end();
            ask_for = ASK_NONE;
            return;
        }
        const uint32_t hz = (uint32_t)((PAD.val[PAD_FREQ] + 500.0) / 1000.0) * 1000u;
        if(ask_for == ASK_SUB) CFG.sub_hz = hz;
        else if(ask_for >= ASK_SCAN0 && ask_for < ASK_SCAN0 + CFG_SCAN) CFG.scan_hz[ask_for - ASK_SCAN0] = hz;
        else if(ask_for == ASK_MESH) CFG.mesh_hz = hz == mesh_preset_hz(mesh_p()) ? 0 : hz;
        cfg_mark(CFGD_MAIN, now);
        char t[20];
        snprintf(t, sizeof(t), "%.3f MHZ", hz / 1e6);
        toast(t, now);
    }
    pad_ask_end();
    ask_for = ASK_NONE;
}

static uint32_t trk_t;
void apps_tick(uint32_t now)
{
    ask_tick(now);
    bv_sample(now);
    if(save_wait) {
        const int saved = sub_save_result(save_id, save_at);
        if(saved || now - save_at > 4000) {
            save_wait = false;
            if(ui_info_active() && ik == IK_SIG && info_id == save_id)
                toast(saved > 0 ? "SAVED TO SD" : saved < 0 ? "SAVE FAILED" : "SAVE TIMED OUT", now);
        }
    }
    if(ui_level() == 3 && ui_cur_mode() == MD_SCAN && CFG.sub_lock && job_current() == JOB_WATCH && V.w_n > 1 && !fresh(t_uijob, now, 2500)) {
        for(unsigned i = 0; i < V.w_n; i++)
            if(V.w[i].on) {
                char t[20];
                CFG.sub_hz = V.w[i].hz;
                cfg_mark(CFGD_MAIN, now);
                ui_go_mode(MD_READ, now);
                snprintf(t, sizeof(t), "LOCK %.3f", V.w[i].hz / 1e6);
                toast(t, now);
                V.poke++;
                break;
            }
    }
    const unsigned iv = TRACK_S[CFG.gps_track % 4];
    if(iv && V.gps_fix && (!trk_t || now - trk_t >= iv * 1000u)) {
        trk_t = now ? now : 1;
        char l[120];
        snprintf(l, sizeof(l), "%s,%.6f,%.6f,%.1f,%.1f,%u", stamp(), V.lat, V.lon, (double)V.alt, (double)V.gps_kmh, V.gps_sats);
        sd_put(SDF_TRACK, l);
    }
}

static const char *pad_out_badge(void)
{
    static char b[24];
    b[0] = 0;
    if(PAD.to & PAD_TO_LINE) strcat(b, link_subscribed() ? "USB+P4" : "USB");
    if(PAD.hid) strcat(b, b[0] ? (PAD.hid == 2 ? "+BT" : "+BT?") : (PAD.hid == 2 ? "BT" : "BT?"));
    if(PAD.to & PAD_TO_RADIO) strcat(b, b[0] ? "+RF" : "RF");
    if(PAD.to & PAD_TO_WIFI) strcat(b, b[0] ? "+WF" : "WF");
    return b[0] ? b : "OFF";
}
static void stick_well(int cx, int cy, int r)
{
    circle(cx, cy, r, true);
    hline(cx - 2, cx + 2, cy, true); vline(cx, cy - 2, cy + 2, true);
    if(!PAD.stick_ok) { small(cx - small_w("NO STICK") / 2, cy + r + 3, "NO STICK", true); return; }
    const int sx = cx + (int)lroundf(PAD.sx * (float)(r - 4)), sy = cy + (int)lroundf(PAD.sy * (float)(r - 4));
    if(sx != cx || sy != cy) line(cx, cy, sx, sy, true);
    fill(sx - 2, sy - 1, sx + 2, sy + 1, true);
    fill(sx - 1, sy - 2, sx + 1, sy + 2, true);
}
static void keycap(int x, int y, int w, const char *l, bool lit)
{
    if(lit) { fill(x, y, x + w, y + 8, true); small(x + (w - small_w(l)) / 2 + 1, y + 2, l, false); }
    else { rframe(x, y, x + w, y + 8, true); small(x + (w - small_w(l)) / 2 + 1, y + 2, l, true); }
}
#define TRAIL 14
static int32_t trail_x[TRAIL], trail_y[TRAIL];
static int trail_n;
static int32_t view_x, view_y;
static void draw_pad_mouse(uint32_t now)
{
    clear();
    header("MOUSE", pad_out_badge());
    stick_well(18, 31, 16);
    const int x0 = 40, y0 = 12, x1 = W - 1, y1 = 46, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    rframe(x0, y0, x1, y1, true);
    const int bw = x1 - x0 - 8, bh = y1 - y0 - 10;
    if(!trail_n || (PAD.px == 0 && PAD.py == 0 && (trail_x[0] || trail_y[0]))) {
        trail_n = 0;
        view_x = -(int32_t)(cx - x0) * 24; view_y = -(int32_t)(cy - y0) * 24;
    }
    int mx = (int)((PAD.px - view_x) / 24), my = (int)((PAD.py - view_y) / 24);
    if(mx < 2) { view_x += (mx - 2) * 24; mx = 2; }
    if(mx > bw) { view_x += (mx - bw) * 24; mx = bw; }
    if(my < 2) { view_y += (my - 2) * 24; my = 2; }
    if(my > bh) { view_y += (my - bh) * 24; my = bh; }
    if(!trail_n || PAD.px != trail_x[0] || PAD.py != trail_y[0]) {
        memmove(trail_x + 1, trail_x, sizeof(trail_x[0]) * (TRAIL - 1));
        memmove(trail_y + 1, trail_y, sizeof(trail_y[0]) * (TRAIL - 1));
        trail_x[0] = PAD.px; trail_y[0] = PAD.py;
        if(trail_n < TRAIL) trail_n++;
    }
    for(int i = 1; i < trail_n; i++) {
        const int ax = x0 + (int)((trail_x[i - 1] - view_x) / 24), ay = y0 + (int)((trail_y[i - 1] - view_y) / 24);
        const int bx = x0 + (int)((trail_x[i] - view_x) / 24), by = y0 + (int)((trail_y[i] - view_y) / 24);
        if(ax <= x0 || ax >= x1 || bx <= x0 || bx >= x1 || ay <= y0 || ay >= y1 || by <= y0 || by >= y1) break;
        line(ax, ay, bx, by, true);
    }
    mx += x0; my += y0;
    static const char *const ARROW[] = {"#....", "##...", "#.#..", "#..#.", "#...#", "#.##.", "##..."};
    for(int r = 0; r < 7; r++)
        for(int c = 0; c < 5; c++) {
            if(ARROW[r][c] == '#') px(mx + c, my + r, true);
            else if(c <= r && r < 5) px(mx + c, my + r, false);
        }
    const int v = (int)lroundf(hypotf(PAD.vx, PAD.vy));
    if(v) smallf(x0 + 3, y1 - 6, "%d PX/S", v);
    keycap(x0 + 6, 49, 22, "L", PAD.btn & 1);
    keycap(x0 + 32, 49, 18, "M", PAD.btn & 4);
    keycap(x0 + 54, 49, 22, "R", PAD.btn & 2);
    if(fresh(PAD.t_wheel, now, 250)) {
        const int wx = x0 + 41, wy = PAD.wheel_dir > 0 ? 47 : 59;
        hline(wx - 2, wx + 2, wy, true); px(wx, wy + (PAD.wheel_dir > 0 ? -1 : 1), true);
    }
    small(1, 52, "ALT", true);
    small(1, 58, "HOLD:EXIT", true);
}
/* The dial's ring: radial bars from r0 to r1 at deg (0 = right, clockwise). */
static void ring_bar(int cx, int cy, float deg, float r0, float r1)
{
    const float a = deg / 57.29578f, c = cosf(a), sn = sinf(a);
    line(cx + (int)lroundf(c * r0), cy + (int)lroundf(sn * r0), cx + (int)lroundf(c * r1), cy + (int)lroundf(sn * r1), true);
}
/* A value from 0 to 1: 19 bars over 270 degrees from the lower left, lit up
 * to the value, every third a little longer; the value's own bar reaches
 * in to the hub as the needle. */
static void dial_ring_arc(int cx, int cy, float t)
{
    const int n = 18, lit = (int)lroundf(t * (float)n);
    for(int i = 0; i <= n; i++) {
        const float deg = 135.0f + (float)i * 270.0f / (float)n;
        const bool major = i % 3 == 0;
        if(i == lit) ring_bar(cx, cy, deg, 5.0f, 15.5f);
        else if(i < lit) ring_bar(cx, cy, deg, major ? 9.5f : 11.5f, 15.0f);
        else ring_bar(cx, cy, deg, major ? 12.5f : 14.0f, 15.0f);
    }
}
/* The stick circling: a full ring of short bars and a tail that fades
 * behind the knob the way it turns. */
static void dial_ring_knob(int cx, int cy, float deg)
{
    static float last;
    static int dir = 1;
    float dd = deg - last;
    while(dd > 180.0f) dd -= 360.0f;
    while(dd < -180.0f) dd += 360.0f;
    if(fabsf(dd) > 2.0f) dir = dd > 0 ? 1 : -1;
    last = deg;
    const int n = 24;
    const int head = ((int)lroundf(deg / (360.0f / (float)n)) % n + n) % n;
    for(int i = 0; i < n; i++) {
        const int back = ((head - i) * dir % n + n) % n;   /* bars behind the head, the way it turns */
        const float a = (float)i * 360.0f / (float)n;
        if(back == 0) ring_bar(cx, cy, a, 5.0f, 15.5f);
        else if(back <= 4) ring_bar(cx, cy, a, 8.0f + (float)back * 1.5f, 15.0f);
        else ring_bar(cx, cy, a, 14.0f, 15.0f);
    }
}
static void draw_pad_dial(uint32_t now)
{
    clear();
    const int d = PAD.dial;
    const bool asking = PAD.ask == 1;
    header(asking ? PAD.ask_app : pad_dial_name(d), PAD.knobbing ? "KNOB" : PAD.rate != 0 ? "RUN" : asking ? pad_dial_name(d) : pad_dial_unit(d));
    char v[16];
    pad_dial_text(d, v, sizeof(v));
    const char *fig = v;
    if(d == PAD_PCVOL && !PAD.known[d]) {
        small(2, 20, PAD.net >= 0 ? "+" : "-", true);
        fig = v + 1;
        if(PAD.net == 0) fig = "0";
    }
    const int fx0 = d == PAD_PCVOL && !PAD.known[d] ? 8 : 2, fy = 13;
    const int end = big(fx0, fy, fig, NULL, 1.0f);
    small(end + 3, fy + 10, d == PAD_PCVOL && !PAD.known[d] ? "CLICKS" : pad_dial_unit(d), true);
    if(d == PAD_FREQ) {
        const int want = PAD.place[d] - 3;
        int x = end + 2, k = -1;
        for(int i = (int)strlen(fig) - 1; i >= 0; i--) {
            x -= fig[i] == '.' ? 4 : 11;
            if(fig[i] == '.') continue;
            if(++k == want) { hline(x, x + 8, fy + 17, true); hline(x, x + 8, fy + 18, true); break; }
        }
    }
    const int kx = 110, ky = 30;
    if(PAD.knobbing) dial_ring_knob(kx, ky, PAD.knob_deg);
    else {
        const double lo = d == PAD_FREQ ? 150e6 : 0, hi = d == PAD_FREQ ? 960e6 : d == PAD_OLED ? 255 : d == PAD_THR ? 30 : 100;
        double t = d == PAD_PCVOL && !PAD.known[d] ? 0.5 + PAD.net / 50.0 : (PAD.val[d] - lo) / (hi - lo);
        dial_ring_arc(kx, ky, (float)(t < 0 ? 0 : t > 1 ? 1 : t));
    }
    /* the hub: a click of the knob lights it for a moment */
    if(fresh(PAD.t_knob, now, 150)) fill(kx - 2, ky - 2, kx + 2, ky + 2, true);
    else { circle(kx, ky, 2, true); px(kx, ky, true); }
    const int sy = 38, sx0 = 2, sx1 = 92, sc = (sx0 + sx1) / 2;
    hline(sx0, sx1, sy, true);
    vline(sc, sy - 2, sy + 2, true);
    if(PAD.rate != 0) {
        const float m = fminf(log10f(1.0f + fabsf(PAD.rate)) / log10f(241.0f), 1.0f);
        const int len = (int)lroundf(m * (float)(sc - sx0));
        const int e = PAD.rate > 0 ? sc + len : sc - len;
        fill(PAD.rate > 0 ? sc : e, sy - 1, PAD.rate > 0 ? e : sc, sy + 1, true);
        for(int k = 0; k < 3; k++) {
            const int hx = PAD.rate > 0 ? e + 1 + k : e - 1 - k;
            vline(hx, sy - 2 + k, sy + 2 - k, true);
        }
    }
    char st[24];
    const double step = pad_dial_step(d);
    if(d == PAD_FREQ) snprintf(st, sizeof(st), step >= 1e6 ? "STEP %.0f MHZ" : "STEP %.0f KHZ", step >= 1e6 ? step / 1e6 : step / 1e3);
    else if(d == PAD_PCVOL) snprintf(st, sizeof(st), "1 CLICK 2%%");
    else snprintf(st, sizeof(st), "STEP %.0f", step);
    small(2, 45, st, true);
    small(2, 52, asking ? (d == PAD_FREQ ? "A/Y DIGIT  X/B +-" : "X/B +-") : d == PAD_FREQ ? "A/Y DIGIT  X/B DIAL" : "A/Y STEP  X/B DIAL", true);
    const bool set = fresh(PAD.t_set, now, 900);
    const char *pl = asking ? "OK: USE" : d == PAD_PCVOL || d == PAD_OLED || d == PAD_LEVEL ? "LIVE" : set ? "SET" : "OK: SET";
    const int pw = small_w(pl) + 4;
    if(set) { fill(W - 1 - pw, 52, W - 1, 58, true); small(W + 1 - pw, 53, pl, false); }
    else small(W + 1 - pw, 53, pl, true);
    small(2, 59, asking ? "ALT: CANCEL" : "ALT: EXIT", true);
}
static void draw_pad_keys(uint32_t now)
{
    clear();
    header("MEDIA KEYS", pad_out_badge());
    const int cx = 30, cy = 32;
    fill(cx - 3, cy - 12, cx + 3, cy + 12, true);
    fill(cx - 12, cy - 3, cx + 12, cy + 3, true);
    fill(cx - 1, cy - 1, cx + 1, cy + 1, false);
    small(cx - small_w("VOL+") / 2, cy - 19, "VOL+", true);
    small(cx - small_w("VOL-") / 2, cy + 15, "VOL-", true);
    small(cx - 12 - small_w("PREV") - 2, cy - 2, "PREV", true);
    small(cx + 15, cy - 2, "NEXT", true);
    small(64, 13, "STICK ARROWS", true);
    small(64, 20, "PRESS ENTER", true);
    small(64, 27, "ALT ESC", true);
    if(PAD.key[0]) {
        const bool lit = fresh(PAD.t_key, now, 350);
        char k[12];
        snprintf(k, sizeof(k), "%s", PAD.key);
        for(char *c = k; *c; c++) if(*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
        const int w = (int)strlen(k) * 6 + 8;
        if(lit) { fill(64, 36, 64 + w, 47, true); text_dark(68, 38, k); }
        else { rframe(64, 36, 64 + w, 47, true); text(68, 38, k, false); }
        smallf(66 + w + 2, 40, "%lu", (unsigned long)PAD.keys);
    }
    small(1, 58, "ALT HOLD: EXIT", true);
}
int pad_draw(uint32_t now)
{
    if(PAD.mode == PAD_MOUSE) draw_pad_mouse(now);
    else if(PAD.mode == PAD_DIAL) draw_pad_dial(now);
    else draw_pad_keys(now);
    const bool moving = PAD.sx != 0 || PAD.sy != 0 || fresh(PAD.t_click, now, 300) || fresh(PAD.t_wheel, now, 300) ||
                        fresh(PAD.t_dial, now, 300) || fresh(PAD.t_key, now, 400) || fresh(PAD.t_set, now, 950);
    return moving ? 100 : 250;
}
