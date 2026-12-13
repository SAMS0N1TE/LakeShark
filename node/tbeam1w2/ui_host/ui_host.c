/* Renders the node's OLED screens on the host, from made-up but plausible
 * view data, to raw 1024-byte frames that render.py turns into PNG and GIF.
 *
 *     python node/tbeam1w2/ui_host/render.py [outdir]
 */
#include "node.h"
#include "node_ui.h"
#include "node_ui_int.h"
#include "node_receive.h"
#include "node_watch.h"
#include "node_map.h"
#include "node_sound.h"
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

node_view_t V;
static uint64_t gps_time;
uint64_t gps_utc_at_us(void) { return gps_time; }
bool gps_place(int32_t *lat, int32_t *lon)
{
    if(!V.gps_fix) return false;
    *lat = (int32_t)lround(V.lat * 1e6);
    *lon = (int32_t)lround(V.lon * 1e6);
    return true;
}
const char *hw_sound_test(void) { return "SET PIN IN PINS"; }
static bool s_link = true, s_wd = false, s_watch;
static watch_core_t watch_fixture;
static watch_row_t watch_notice;
bool watch_running(void) { return s_watch; }
unsigned watch_take_notice(int8_t *best)
{
    const unsigned found = watch_notice.found;
    *best = watch_notice.best;
    watch_notice.found = 0;
    return found;
}
unsigned watch_snapshot(watch_row_t *out, unsigned cap)
{
    unsigned n = 0;
    for(unsigned i = 0; i < WATCH_CAP && n < cap; i++)
        if(watch_fixture.track[i].row.found) out[n++] = watch_fixture.track[i].row;
    return n;
}
static job_kind s_job = JOB_IDLE;
bool link_up(void) { return s_link; }
bool link_subscribed(void) { return true; }
int link_rssi(void) { return -58; }
bool wd_on(void) { return s_wd; }
job_kind job_current(void) { return s_job; }
const char *job_name(job_kind k) { static const char *const N[] = {"idle", "watch", "survey", "census", "mesh", "app", "replay", "pagers", "meters"}; return N[k]; }
static unsigned s_pages;
receive_tune_t receive_tune(bool meter)
{
    return meter ? (receive_tune_t){.hz = 913600000, .hits = 4, .scan = true}
                 : (receive_tune_t){.hz = 931937500, .scan = true};
}
static lsm_store_t s_meters;
unsigned receive_pages(void) { return s_pages; }
bool receive_page(unsigned i, node_page_t *out)
{
    if(i >= s_pages) return false;
    static const char *const demo[] = {
        "LakeShark bench drill. Bring two spare batteries to the north dock. End of test.",
        "81421-5550",
        ""
    };
    *out = (node_page_t){.capcode = 2097151u - i * 712316u, .rate = pager_rates[i], .func = i,
                         .kind = "ANT"[i], .len = (uint32_t)strlen(demo[i]),
                         .day = 20261212, .seconds = 38000u - i * 150u,
                         .hz = i ? pager_us_hz[i] : 152600000u};
    snprintf(out->text, sizeof(out->text), "%s", demo[i]);
    return true;
}
int receive_meter_order(uint8_t out[LSM_MAX]) { return lsm_order(&s_meters, out); }
bool receive_meter(unsigned slot, lsm_meter_t *out)
{
    if(slot >= LSM_MAX || !s_meters.m[slot].used) return false;
    *out = s_meters.m[slot];
    return true;
}
/* the SD app screen with no app open (node_napp.c is not in the host build) */
const char *napp_name(void) { return NULL; }
const char *napp_file(void) { return ""; }
bool apps_native(int i) { (void)i; return false; }
int apps_find_native(const char *n) { (void)n; return -1; }
bool napp_is_open(const char *f) { (void)f; return false; }
bool napp_radio_of(const char *f) { (void)f; return false; }
const char *napp_radio_name(void) { return NULL; }
unsigned napp_frame_ms(void) { return 0; }
void napp_draw(uint32_t now) { (void)now; clear(); header("SD APP", NULL); empty_note("no app open", "APPS: PICK A .ELF APP"); }
bool napp_key(int key, uint32_t now) { (void)key; (void)now; return false; }
void napp_tick(uint32_t now) { (void)now; }
static float s_batt = 7.62f;
float node_battery_v(void) { return s_batt; }
static float s_pa = 27.5f;
float node_pa_c(void) { return s_pa; }
#include "ls_rid.h"
static bool s_dr;
bool drones_on(void) { return s_dr; }
void ui_run(const char *cmd)
{
    printf("ui_run %s\n", cmd);
    if(!strcmp(cmd, "wd on")) s_wd = true;
    if(!strcmp(cmd, "wd watch")) s_wd = s_watch = true;
    if(!strcmp(cmd, "wd off")) s_wd = s_watch = false;
    if(!strcmp(cmd, "drones on")) s_dr = true;
    if(!strcmp(cmd, "drones off")) s_dr = false;
    if(!strcmp(cmd, "drones clear")) ls_rid_clear();
}
bool ui_live(void) { return false; }
#include "node_apps.h"
#include "node_sd.h"
static const struct { const char *name, *info, *rows[4]; } APPS[] = {
    {"BANDS", "walk the ISM bands", {"433 BAND", "315 BAND", "WALK", NULL}},
    {"FOBS", "fobs, remotes, bells", {"433.92", "315.00", "345.00", "HUNT 433+315"}},
    {"GMRS", "FRS and GMRS key-ups", {"CH 1-6", "CH 15-20", "SWEEP", NULL}},
};
static int s_run = -1;
static bool s_saved;
static sub_tx_view_t s_tx = {.dbm = -9};
unsigned sub_saved_count(void) { return s_saved ? 2 : 0; }
bool sub_saved_get(unsigned i, sub_saved_t *out)
{
    if(i > 1 || !s_saved) return false;
    if(i == 1) {
        *out = (sub_saved_t){.file = "WEATHER.sub", .signal = {.hz = 915320000, .n = 78, .dev = 25000, .proto = "WH31E"}};
    } else {
        *out = (sub_saved_t){.file = "PORCH-SENSOR.sub",
            .signal = {.hz = 433920000, .n = 100, .proto = "EV1527", .value = "24B 0xA1B2C3"}};
    }
    unsigned us;
    return sub_plot(i, 1, out->plot, &us);
}
int sub_save_result(uint32_t id, uint32_t since) { return id > 0 && since > 0 ? 1 : 0; }
sub_tx_view_t sub_tx_view(void) { return s_tx; }
bool sub_plot(unsigned slot, uint32_t id, uint8_t out[SUB_PLOT], unsigned *us)
{
    if(!id || slot > 2) return false;
    unsigned x = 0;
    const unsigned widths[] = {2, 20, 3, 1, 1, 3, 2, 4, 3, 2, 2, 3};
    for(unsigned i = 0; x < SUB_PLOT; i++) {
        for(unsigned j = 0; j < widths[i % 12] && x < SUB_PLOT; j++) out[x++] = i % 2 ? 1 : 2;
    }
    *us = 21300;
    return true;
}
int apps_count(void) { return 3; }
const char *apps_name(int i) { return i >= 0 && i < 3 ? APPS[i].name : ""; }
const char *apps_info(int i) { return i >= 0 && i < 3 ? APPS[i].info : ""; }
int apps_rows(int i) { int n = 0; while(i >= 0 && i < 3 && n < 4 && APPS[i].rows[n]) n++; return n; }
const char *apps_row(int i, int r) { return r >= 0 && r < apps_rows(i) ? APPS[i].rows[r] : ""; }
int apps_running(void) { return s_run; }
int apps_running_row(void) { return 3; }
const char *apps_doing(void) { return "WAIT 12"; }
int sd_state(void) { return SD_LOGGING; }
bool sd_mounted(void) { return true; }
#include "node_pad.h"
pad_t PAD = {.to = PAD_TO_LINE, .speed = 1400, .stick_ok = true};
bool pad_active(void) { return PAD.mode != PAD_OFF; }
#include "node_padrf.h"
bool padrf_paired(void) { return true; }
bool padwifi_ready(void) { return false; }
bool padwifi_active(void) { return false; }
static int s_sens = 1;
void node_heap(unsigned *a, unsigned *b) { *a = 163 * 1024; *b = 7900000; }
static int led_m = 1, fan_m = 0;
int hw_led_mode(void) { return led_m; }
int hw_fan_mode(void) { return fan_m; }
void hw_set_led(int m) { led_m = ((m % 3) + 3) % 3; }
void hw_set_fan(int m) { fan_m = ((m % 3) + 3) % 3; }
const char *hw_led_name(int m) { static const char *n[] = {"OFF", "RF", "ON"}; return n[m]; }
const char *hw_fan_name(int m) { static const char *n[] = {"AUTO", "ON", "OFF"}; return n[m]; }
bool hw_fan_on(void) { return false; }
bool hw_pps_locked(void) { return true; }
uint32_t hw_pps_count(void) { return 120; }
static const char *const MP[] = {"LongFast", "MediumFast", "ShortFast", "LongSlow", "MediumSlow", "ShortSlow", "LongModerate", "MeshCore",
    "Z-Wave US", "BLE ch37", "BLE ch38", "BLE ch39", "Zigbee 11", "Zigbee 15", "Zigbee 20", "Zigbee 25"};
static const char *const MT[] = {"LF", "MF", "SF", "LS", "MS", "SS", "LM", "MC", "ZW", "B37", "B38", "B39", "Z11", "Z15", "Z20", "Z25"};
int mesh_presets(void) { return 16; }
const char *mesh_preset_name(int i) { return MP[i]; }
const char *mesh_preset_tag(int i) { return MT[i]; }
uint32_t mesh_preset_hz(int i) { (void)i; return 906875000u; }
int mesh_preset_find(const char *x) { for(int i = 0; i < 16; i++) if(!strcmp(x, MT[i])) return i; return -1; }
int keys_sens(void) { return s_sens; }
/* the pin map (pins_core.c is in the host build; node_pins.c is not) */
#include "node_pins.h"
static int8_t s_pins[PR_N];
static bool s_pins_ok;
const int8_t *pins_map(void) { if(!s_pins_ok) { pins_defaults(s_pins); s_pins_ok = true; } return s_pins; }
int pins_get(int r) { return r >= 0 && r < PR_N ? pins_map()[r] : -1; }
int pins_set_map(const int8_t m[PR_N], char *why, unsigned n) { if(pins_check(m, why, n)) return -1; pins_map(); memcpy(s_pins, m, sizeof(s_pins)); return 0; }
bool pins_i2c_changed(void) { int8_t d[PR_N]; pins_defaults(d); return memcmp(d + PR_STICK_SDA, pins_map() + PR_STICK_SDA, 4) != 0; }
void pins_tick(uint32_t now, bool idle) { (void)now; (void)idle; }
int uf2_state(void) { return UF2_EMPTY; }
const char *uf2_state_name(int s) { return s == UF2_READY ? "READY" : s == UF2_EMPTY ? "NONE" : "OLD MAP"; }
void keys_set_sens(int v) { s_sens = v; }
const char *keys_sens_name(int v) { static const char *const N[3] = {"LOW", "MID", "HIGH"}; return N[v]; }
static const char *const DN[PAD_DIALS] = {"PC VOL", "FREQ", "THRESH", "OLED", "LEVEL"};
static const char *const DU[PAD_DIALS] = {"%", "MHz", "dB", "", ""};
const char *pad_dial_name(int d) { return DN[d]; }
const char *pad_dial_unit(int d) { return DU[d]; }
double pad_dial_step(int d) { return pow(10.0, PAD.place[d]); }
void pad_dial_text(int d, char *out, unsigned cap)
{
    if(d == PAD_FREQ) snprintf(out, cap, "%.3f", PAD.val[d] / 1e6);
    else if(d == PAD_PCVOL && !PAD.known[d]) snprintf(out, cap, "%+d", PAD.net);
    else snprintf(out, cap, "%d", (int)lround(PAD.val[d]));
}


void node_emit(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("emit ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
void sd_put(int kind, const char *line) { printf("sd_put %d %s\n", kind, line); }
void sd_info(unsigned *card_mb, unsigned *free_mb, unsigned *session, unsigned *queued) { *card_mb = 30436; *free_mb = 29870; *session = 41; *queued = 3; }
void oled_contrast(int v) { (void)v; }
static int s_ask;
void pad_ask(int d, const char *app) { PAD.mode = PAD_DIAL; PAD.dial = d; PAD.ask = 1; snprintf(PAD.ask_app, sizeof(PAD.ask_app), "%s", app); s_ask = 1; }
int pad_ask_state(void) { return PAD.ask; }
void pad_ask_end(void) { PAD.ask = 0; PAD.mode = PAD_OFF; }
void pad_dial_put(int d, double v) { PAD.val[d] = d == PAD_FREQ ? v * 1e6 : v; }
const char *cen_mod_name(unsigned m) { return m == 1 ? "fsk" : m == 2 ? "wide" : m == 3 ? "cw" : "ook"; }
static unsigned char nv_cfg[4096], nv_sig[4096], nv_wpt[4096];
static size_t nv_cfg_n, nv_sig_n, nv_wpt_n;
static unsigned char *nv_slot(const char *key, size_t **n)
{
    if(!strcmp(key, "cfg")) { *n = &nv_cfg_n; return nv_cfg; }
    if(!strcmp(key, "sig")) { *n = &nv_sig_n; return nv_sig; }
    *n = &nv_wpt_n;
    return nv_wpt;
}
bool cfg_nv_load(const char *key, void *p, size_t n)
{
    size_t *have;
    unsigned char *b = nv_slot(key, &have);
    if(*have != n) return false;
    memcpy(p, b, n);
    return true;
}
void cfg_nv_save(const char *key, const void *p, size_t n)
{
    size_t *have;
    unsigned char *b = nv_slot(key, &have);
    if(n > 4096) return;
    memcpy(b, p, n);
    *have = n;
    printf("nv save %s %u\n", key, (unsigned)n);
}

static const char *outdir = ".";
static void save(const char *name)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s.fb", outdir, name);
    FILE *f = fopen(p, "wb");
    if(!f) { perror(p); exit(1); }
    fwrite(ui_fb, 1, sizeof(ui_fb), f);
    fclose(f);
}
static uint32_t T = 5000;
static void run(const char *name, int frames, void (*tick)(int i))
{
    char n[128];
    for(int i = 0; i < frames; i++) {
        if(tick) tick(i);
        int d = ui_frame(T, false);
        snprintf(n, sizeof(n), "%s_%03d", name, i);
        save(n);
        T += d < 66 ? (uint32_t)d : 66u;
    }
}
static void still(const char *name)
{
    for(int i = 0; i < 12; i++) { ui_tick(T, s_job == JOB_IDLE); ui_frame(T, false); T += 250; }
    save(name);
}
static void key(int k) { ui_key(k, T); T += 50; }
int64_t ui_host_us(void) { return (int64_t)T * 1000; }

/* Remote ID adverts as an aircraft sends them (ASTM F3411 layouts) */
static void le16(uint8_t *p, unsigned x) { p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); }
static void le32(uint8_t *p, int32_t x) { uint32_t u = (uint32_t)x; for(int i = 0; i < 4; i++) p[i] = (uint8_t)(u >> (8 * i)); }
static unsigned alt_enc(double m) { return (unsigned)lround((m + 1000) * 2); }
static void rid_basic(uint8_t *m, const char *id, int ua)
{
    memset(m, 0, 25); m[0] = 0x02; m[1] = (uint8_t)(1 << 4 | ua); memcpy(m + 2, id, strlen(id));
}
static void rid_loc(uint8_t *m, int status, double lat, double lon, double geo, double h, double spd, int trk, double vs)
{
    memset(m, 0, 25);
    m[0] = 0x12; m[1] = (uint8_t)(status << 4 | (trk >= 180 ? 2 : 0));
    m[2] = (uint8_t)(trk % 180); m[3] = (uint8_t)lround(spd / 0.25); m[4] = (uint8_t)(int8_t)lround(vs / 0.5);
    le32(m + 5, (int32_t)lround(lat * 1e7)); le32(m + 9, (int32_t)lround(lon * 1e7));
    le16(m + 13, alt_enc(geo - 2)); le16(m + 15, alt_enc(geo)); le16(m + 17, alt_enc(h));
}
static void rid_sys(uint8_t *m, double lat, double lon)
{
    memset(m, 0, 25); m[0] = 0x42; m[1] = 1; le32(m + 2, (int32_t)lround(lat * 1e7)); le32(m + 6, (int32_t)lround(lon * 1e7));
    le16(m + 10, 1); le16(m + 13, alt_enc(120)); le16(m + 15, alt_enc(0));
}
static void rid_self(uint8_t *m, const char *t) { memset(m, 0, 25); m[0] = 0x32; memcpy(m + 2, t, strlen(t)); }
/* one pack of n messages in BLE service data, from mac at rssi */
static void rid_send(uint8_t mac0, bool wifi, int rssi, const uint8_t (*msg)[25], int n)
{
    uint8_t mac[6] = {mac0, 0x5e, 0x10, 0x7a, 0x60, 0x48};
    uint8_t pk[3 + 25 * 4] = {0xf2, 25, (uint8_t)n};
    for(int i = 0; i < n; i++) memcpy(pk + 3 + 25 * i, msg[i], 25);
    const size_t pn = 3 + 25 * (size_t)n;
    if(wifi) {
        uint8_t b[1 + sizeof(pk)] = {9};
        memcpy(b + 1, pk, pn);
        ls_rid_wifi(mac, rssi, b, pn + 1, ui_host_us());
    } else {
        uint8_t ad[255] = {(uint8_t)(pn + 5), 0x16, 0xfa, 0xff, 0x0d, 4};
        memcpy(ad + 6, pk, pn);
        ls_rid_advert(mac, 1, rssi, ad, pn + 6, ui_host_us());
    }
}
static void keys(int k, int n) { for(int i = 0; i < n; i++) key(k); }

static void tick_home(int i)
{
    if(i % 3 == 0) V.events += 2;
    if(i == 4 || i == 14) V.cmds++;
}
static void add_burst(float t, float off, float dur, float db)
{
    const unsigned k = V.xt_head % XT_KEEP;
    V.xt[k].t = t; V.xt[k].off = off; V.xt[k].dur = dur; V.xt[k].db = db;
    V.xt_head++;
    V.xt_bursts++;
}
static void tick_survey(int i)
{
    for(int c = 0; c < SV_BINS; c++) {
        const float hz = 433.05f + 1.74f * ((float)c + 0.5f) / SV_BINS;
        float db = -84.0f + (float)(rand() % 7);
        if(fabsf(hz - 433.315f) < 0.012f) db = -54.0f + (float)(rand() % 3);
        if((i % 5) < 2 && fabsf(hz - 433.92f) < 0.03f) db = -58.0f + (float)(rand() % 4) - 10.0f * fabsf(hz - 433.92f) / 0.03f;
        if(i == 9 && fabsf(hz - 434.42f) < 0.02f) db = -63.0f;
        V.sv_db[c] = (int8_t)db;
        if(V.sv_pk[c] < V.sv_db[c]) V.sv_pk[c] = V.sv_db[c];
    }
    memcpy(V.sv_wf[V.sv_pass % SV_WF], V.sv_db, SV_BINS);
    V.sv_pass++;
}
static void sig(int i, uint32_t hz, int mod, int baud, int dev, int db, int snr, int n, uint32_t age_s, uint32_t first_s)
{
    V.sig[i].id = (uint32_t)i + 1;
    V.sig[i].hz = hz; V.sig[i].mod = (uint8_t)mod; V.sig[i].baud = (uint16_t)baud; V.sig[i].dev = (uint16_t)dev;
    V.sig[i].db = (int8_t)db; V.sig[i].snr = (int8_t)snr; V.sig[i].n = (uint16_t)n;
    V.sig[i].last_ms = T - age_s * 1000u; V.sig[i].first_ms = T - first_s * 1000u; V.sig[i].dur_ms = 120;
    V.sig[i].lv_n = (uint8_t)(n < SIG_LV ? n : SIG_LV + 3);
    for(int k = 0; k < SIG_LV; k++) V.sig[i].lv[k] = (int8_t)(snr - 4 + (k * 7 + i * 3) % 9);
    V.sig[i].lat = 41482130; V.sig[i].lon = -81801190;
    if((unsigned)i + 1 > V.sig_n) V.sig_n = (unsigned)i + 1;
}
static void wd(wd_item_t *e, const char *name, int rssi, int kind, int ch, const char *auth, int n, uint32_t first, uint32_t last, int seed)
{
    for(int k = 0; k < 6; k++) e->a[k] = (uint8_t)(0x10 * (seed + 1) + k * 7);
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->auth, sizeof(e->auth), "%s", auth);
    e->rssi = (int8_t)rssi; e->best = (int8_t)(rssi + 9); e->kind = (uint8_t)kind; e->ch = (uint8_t)ch; e->n = (uint16_t)n;
    const uint32_t s = T / 1000u;
    e->first_s = s - first; e->last_s = s - last;
    e->rh_n = WD_RH;
    for(int k = 0; k < WD_RH; k++) e->rh[k] = (int8_t)(rssi - 6 + (k * 5 + seed) % 11);
}

int main(int argc, char **argv)
{
    if(argc > 1) outdir = argv[1];
    memset(&V, 0, sizeof(V));
    cfg_load();
    V.radio_ok = true; V.lr_major = 1; V.lr_minor = 24; V.session_khz = 16000;
    V.gps_fix = true; V.gps_sats = 9; V.gps_view = 14; V.gps_hdop = 1.1f;
    V.lat = 41.48213; V.lon = -81.80119; V.alt = 212; V.gps_kmh = 38; V.gps_course = 245;
    snprintf(V.utc, sizeof(V.utc), "18:42:07"); snprintf(V.date, sizeof(V.date), "2026-12-11");
    V.events = 120; V.cmds = 4;
    for(int i = 0; i < 40; i++) ui_log(i & 1 ? "ST up=1013 job=idle" : "WF -79 ch6 wpa2 Drive");
    static const char *const ST[] = {"radio power", "LR2021 boot", "TCXO", "calibrate", "BLE up", "GPS", "ready"};
    for(int i = 0; i < 7; i++) { char n[32]; ui_splash(ST[i], i, 6, T); snprintf(n, sizeof(n), "splash_%03d", i); save(n); }
    T = 3600000u;
    ui_init(T);
    still("01_desk");
    run("desk_anim", 24, tick_home);
    key(UI_RIGHT); still("01b_desk_fav");
    key(UI_LEFT);
    key(UI_DOWN); still("02_menu");
    key(UI_OK); still("03_sub_app");

    s_job = JOB_CENSUS;
    V.xt_hz = 433920000; V.xt_rate = 500000; V.xt_floor = -59.2f; V.xt_ids = 4;
    for(int i = 0; i < 9; i++) add_burst(4.0f * (float)i, 38830.0f + (float)(i % 3) * 40.0f, 122.0f, -51.0f);
    for(int i = 0; i < 14; i++) add_burst(0.2f * (float)i + 40.0f, 79800.0f, 31.0f, -54.0f);
    sig(0, 433958800, 0, 2400, 0, -51, 12, 12, 1, 300);
    sig(1, 434000000, 0, 4894, 0, -54, 6, 40, 3, 900);
    sig(2, 433420000, 1, 4800, 25000, -62, 9, 3, 44, 600);
    sig(3, 315000000, 0, 1000, 0, -70, 7, 5, 620, 1500);
    sig(4, 433877000, 0, 1666, 0, -66, 5, 1, 1800, 1800);
    sig(5, 345000000, 0, 3300, 0, -60, 15, 8, 3500, 3600);
    V.sig[0].raw = (sub_signal_t){.hz = 433958800, .n = 102, .proto = "EV1527", .value = "24B 0xA1B2C3"};
    V.sig[1].raw = (sub_signal_t){.hz = V.sig[1].hz, .n = 61, .baud = 4894, .min_us = 202};
    V.sig[2].raw = (sub_signal_t){.hz = 433420000, .n = 86, .dev = 25000, .proto = "Acu-Tower", .value = "21.4C"};
    key(UI_OK); still("04_read");
    key(UI_OK); still("06_signal");
    key(UI_RIGHT); still("06c_replay_disarmed");
    s_tx.armed = true; s_tx.id = V.sig[0].id; key(UI_UP); still("06d_replay_armed");
    s_tx.sending = true; s_tx.done = 2; s_tx.total = 3; still("06e_replay_progress");
    s_tx.sending = false; s_tx.done = 3; snprintf(s_tx.result, sizeof(s_tx.result), "done");
    still("06f_replay_done");
    key(UI_BACK);
    s_tx = (sub_tx_view_t){.dbm = -9};
    key(UI_OK); T += 200; ui_frame(T, false); save("06b_signal_saved"); T += 3000;
    key(UI_BACK); key(UI_RIGHT); still("07_read_lake"); key(UI_LEFT);
    key(UI_CFG); still("08_sub_config");
    keys(UI_DOWN, 2); key(UI_RIGHT); still("09_sub_config_thr");
    keys(UI_DOWN, 6); still("10_sub_config_scan");
    key(UI_BACK);

    s_job = JOB_SURVEY;
    V.sv_lo = 433050000; V.sv_hi = 434790000; V.sv_pass = 0;
    for(int c = 0; c < SV_BINS; c++) V.sv_pk[c] = -128;
    ui_show_mode(MD_ANLZ, T);
    run("analyzer_anim", 24, tick_survey);
    still("11_analyzer");

    s_job = JOB_WATCH;
    V.w_n = 1; V.w[0].hz = 433920000; V.w[0].floor_db = -62.8f; V.w[0].db = -49.0f; V.w[0].keyups = 9; V.w[0].on = true;
    for(int k = 0; k < HIST; k++) V.w[0].hist[k] = (uint8_t)((k % 17) < 3 ? 11 : 1 + (k % 2));
    V.w_cycles = 380;
    ui_show_mode(MD_WATCH, T); still("12_watch");
    V.w_n = 4; V.w[0].on = false;
    const uint32_t HZ[4] = {433920000, 315000000, 345000000, 390000000};
    for(int c = 1; c < 4; c++) {
        V.w[c].hz = HZ[c]; V.w[c].floor_db = -96.0f; V.w[c].db = -94.0f + (c == 2 ? 19.0f : 0.0f); V.w[c].keyups = (uint32_t)c;
        V.w[c].on = c == 2;
        for(int k = 0; k < HIST; k++) V.w[c].hist[k] = (uint8_t)(((k + c * 11) % 29) < 4 ? 8 + c : 1);
    }
    ui_show_mode(MD_SCAN, T); still("13_scanner");

    s_job = JOB_IDLE;
    s_saved = true;
    ui_show_mode(MD_SAVED, T); still("14_saved");
    key(UI_OK); still("15_saved_info");
    key(UI_OK); still("15b_saved_replay");
    s_tx.armed = true; still("15c_saved_replay_armed");
    s_tx.armed = false;
    key(UI_BACK);
    key(UI_BACK);

    {
        static const struct { const char *n, *l; int r, s; unsigned age, c; } M[] = {
            {"Harbor Base", "TXT", -71, 9, 4, 22}, {"KD8XYZ mob", "POS", -96, -3, 31, 6}, {"!a1b2c3d4", "ENC", -112, -14, 95, 2},
            {"Ridge Rptr", "TELEM", -88, 4, 140, 40}, {"Tug 7", "NODE", -104, -8, 600, 3}, {"#4e", "ADVERT", -99, 1, 1200, 1}};
        V.mesh_hz = 906875000u; V.mesh_preset = 0; V.mesh_pkts = 74; V.mesh_bad = 9;
        for(unsigned i = 0; i < 6; i++) {
            V.mesh[i].id = 0x1000 + i; V.mesh[i].kind = i == 5 ? 'C' : 'T';
            snprintf(V.mesh[i].name, sizeof(V.mesh[i].name), "%s", M[i].n);
            snprintf(V.mesh[i].last, sizeof(V.mesh[i].last), "%s", M[i].l);
            V.mesh[i].rssi = (int8_t)M[i].r; V.mesh[i].snr = (int8_t)M[i].s; V.mesh[i].count = (uint16_t)M[i].c;
            V.mesh[i].last_ms = T - M[i].age * 1000u; V.mesh[i].hops = (uint8_t)(i % 3);
            V.mesh[i].rh_n = WD_RH;
            for(int k = 0; k < WD_RH; k++) V.mesh[i].rh[k] = (int8_t)(M[i].r - 5 + (k * 3 + (int)i) % 9);
        }
        V.mesh[1].has_pos = true; V.mesh[1].lat = 41490120; V.mesh[1].lon = -81790010;
        V.mesh_n = 6;
        static const struct { const char *s; uint32_t id; } L[] = {{"Ridge Rptr TELEM bat 87", 0x1003}, {"Harbor Base NODE", 0x1000}, {"KD8XYZ mob POS 41.4901", 0x1001},
                                                                   {"!a1b2c3d4 ENC 48B", 0x1002}, {"Harbor Base TXT on ch 0", 0x1000}, {"KD8XYZ mob TXT omw", 0x1001}};
        for(unsigned i = 0; i < 6; i++) { snprintf(V.mesh_log[i].s, sizeof(V.mesh_log[i].s), "%s", L[i].s); V.mesh_log[i].id = L[i].id; }
        V.mesh_log_head = 6;
        s_job = JOB_MESH;
        ui_show_mode(MD_NODES, T); still("16_nodes");
        key(UI_DOWN); key(UI_OK); still("17_node_info");
        key(UI_BACK); key(UI_RIGHT); still("18_packets");
        key(UI_UP); still("18b_packets_pick");
        ui_go_cfg(CP_MESH, T); still("19_mesh_config");
        key(UI_BACK);
        V.mesh_lora = 1; V.mesh_cfg = (ml_lora){11, 250000, 5, 0x2B, 16};
        V.mfwd = 41; V.mfwd_ms = T - 7000u; V.mfwd_rssi = -88; V.mfwd_snr = 6; V.mfwd_len = 61;
        V.mtx_pa = 31.4f;
        ui_show_mode(MD_LINK, T); still("19b_link_safe");
        V.mtx_armed = 1; V.mtx_dbm = -9; V.mtx_sent = 3; V.mtx_ms = T - 12000u; V.mtx_len = 44; V.mtx_q = 1;
        still("19c_link_armed");
        V.mtx_armed = 0; V.mtx_latch = 1; V.mtx_pa = 71.2f; s_pa = 71.2f; V.mtx_fail = 1; V.mtx_q = 0;
        still("19d_link_hot");
        V.mtx_latch = 0; V.mtx_pa = 31.4f; s_pa = 27.5f; V.mtx_fail = 0; V.mtx_sent = 0; V.mfwd = 0;
        V.mesh_preset = 9; V.mesh_hz = 2402000000u;
        static const char *const BN[] = {"iPhone", "Tile", "JBL Flip 5", "Galaxy Watch", "AirTag", "LE-Bose"};
        for(unsigned i = 0; i < 6; i++) {
            V.mesh[i].kind = 'B';
            snprintf(V.mesh[i].name, sizeof(V.mesh[i].name), "%s", BN[i]);
            snprintf(V.mesh[i].last, sizeof(V.mesh[i].last), "%s", i & 1 ? "NCONN" : "ADV");
        }
        const uint8_t bodycam[] = {8, 9, 'B', 'o', 'd', 'y', 'c', 'a', 'm'};
        nc_match_t m = nc_ble(NULL, true, bodycam, sizeof(bodycam), NULL, 0);
        V.mesh[0].classified = m.id; V.mesh[0].hint = m.hint;
        ui_show_mode(MD_BLE, T); key(UI_UP); still("20_ble_adv");
        key(UI_OK); still("20b_ble_adv_info"); key(UI_BACK);
        s_job = JOB_IDLE;
    }

    s_wd = true;
    V.wf_aps = 148; V.bl_devs = 59; V.wf_new_min = 12; V.bl_new_min = 3; V.tags = 2;
    static const uint16_t CH[14] = {31, 4, 6, 9, 3, 38, 5, 2, 7, 4, 29, 3, 6, 0};
    memcpy(V.wf_ch, CH, sizeof(CH));
    strcpy(V.wf_last, "Lakeside WiFi"); V.wf_last_rssi = -84;
    static const char *const AP[] = {"Harbor Cafe", "Dock Guest 5G", "", "NETGEAR42", "xfinitywifi", "Lakeside WiFi", "PrintShop", "ATT9b2"};
    static const char *const AU[] = {"WPA2", "WPA2", "WPA2", "WPA2", "OPEN", "WPA3", "WEP", "WPA2"};
    for(int i = 0; i < 8; i++) wd(&V.ap[i], AP[i], -48 - i * 6, 0, 1 + (i * 5) % 11, AU[i], 3 + i * 2, 30 + (unsigned)i * 200, (unsigned)i * 7, i);
    V.ap_n = 8;
    const nc_match_t flock = nc_wifi(V.ap[0].a, "Flock-0A1B2C");
    strcpy(V.ap[0].name, "Flock-0A1B2C");
    V.ap[0].kind = flock.id; V.ap[0].hint = flock.hint;
    static const char *const DV[] = {"", "Pixel 8", "", "", "WH-1000XM4", "Apple Watch", "", "MacBook"};
    static const int DK[] = {NC_FINDMY, NC_FASTPAIR, NC_SMARTTAG, NC_CHIPOLO, NC_AUDIO, NC_APPLE, NC_TILE, NC_MSFT};
    for(int i = 0; i < 8; i++) wd(&V.dev[i], DV[i], -55 - i * 5, DK[i], 0, "", 2 + i, 20 + (unsigned)i * 300, (unsigned)i * 11, i + 3);
    V.dev_n = 8;
    ui_show_mode(MD_DRIVE, T); still("21_drive");
    ui_show_mode(MD_APS, T); still("22_aps");
    key(UI_OK); still("23_ap_info"); key(UI_BACK);
    ui_show_mode(MD_DEVS, T); still("24_ble_devs");
    key(UI_OK); still("24b_dev_info"); key(UI_BACK);

    ui_show_mode(MD_WDWATCH, T); still("watch-off");
    ui_show_mode(MD_WFOUND, T); still("watch-found-empty");
    s_watch = true;
    ui_show_mode(MD_WDWATCH, T); still("watch-running");
    watch_row_t event;
    const watch_place_t point = {41821620, -81482703};
    watch_note(&watch_fixture, flock, V.ap[0].a, WATCH_WIFI, 0, -62, T / 1000 - 65, &point, &event);
    watch_note(&watch_fixture, flock, V.ap[0].a, WATCH_WIFI, 0, -51, T / 1000 - 4, &point, &event);
    watch_notice = event;
    T += 3000;
    ui_screen("home", T);
    ui_tick(T, true);
    ui_frame(T, true); save("watch-toast");
    T += 2000;
    ui_show_mode(MD_WFOUND, T); still("watch-found");
    key(UI_OK); still("watch-detail"); key(UI_BACK);
    V.gps_fix = true; V.lat = 41.821; V.lon = -81.483;
    ui_show_mode(MD_WDWATCH, T); still("watch-radar");
    V.gps_fix = false;
    ui_go_cfg(CP_WD, T);
    keys(UI_DOWN, 6); still("watch-config");
    key(UI_RIGHT); still("watch-config-quiet");
    key(UI_BACK);

    ui_show_mode(MD_POS, T); still("25_gps");
    ui_show_mode(MD_MAP, T); still("map-no-fix");
    key(UI_BACK); still("gps-app-map");
    ui_show_mode(MD_MAP, T);
    key(UI_OK); still("map-home-settings");
    map_peer_set((map_place_t){43444300, -71647800});
    ui_show_mode(MD_MAP, T); still("map-p4-z12");
    map_home_set(true, (map_place_t){43444300, -71647800});
    still("map-home-z12");
    key(UI_RIGHT); key(UI_DOWN); still("map-pan-z12");
    key(UI_OK); keys(UI_LEFT, 2); still("map-home-z10");
    keys(UI_RIGHT, 2);
    ui_show_mode(MD_MAP, T);
    const map_place_t track[] = {
        {43441500, -71654800}, {43442000, -71652000}, {43442700, -71650200},
        {43443400, -71648900}, {43444300, -71647800},
    };
    T += 30000;
    for(unsigned i = 0; i < sizeof(track) / sizeof(*track); i++) {
        const uint32_t time = T - 20000 + i * 5000;
        map_fix(true, track[i], time - 1000, 14 * 60 + 32);
        map_fix(true, track[i], time, 14 * 60 + 32);
    }
    map_observe(MAP_AP, 1, "MILL WIFI", (map_place_t){43446200, -71656700}, T - 1000);
    map_observe(MAP_BLE, 1, "SENSOR 4", (map_place_t){43447800, -71638830}, T - 2000);
    map_observe(MAP_FIND, 1, "FLOCK", (map_place_t){43440600, -71633400}, T - 3000);
    map_observe(MAP_METER, 1, "12345678", (map_place_t){43440000, -71653300}, T - 4000);
    map_observe(MAP_SENSOR, 1, "ACURITE", (map_place_t){43440900, -71658400}, T - 5000);
    map_observe(MAP_MESH, 1, "TBAY", (map_place_t){43443800, -71643500}, T - 6000);
    V.gps_fix = true; V.lat = 43.4443; V.lon = -71.6478; V.gps_course = 72; V.gps_kmh = 5;
    gps_time = T * UINT64_C(1000);
    still("map-track-and-findings");
    key(UI_OK); key(UI_RIGHT); still("map-ap-layer");
    keys(UI_RIGHT, 3); still("map-overzoom-z16");
    keys(UI_LEFT, 4);
    V.gps_fix = false;
    map_fix(false, track[4], T, UINT16_MAX);
    still("map-last-fix");
    cfg_wpt_t w1 = {41490120, -81790010, 20261211, 66000, "CAR"};
    cfg_wpt_t w2 = {41500300, -81820010, 20261211, 67000, "DOCK 3"};
    cfg_wpt_t w3 = {41482990, -81802110, 20261211, 68000, "WP01"};
    cfg_wpt_add(&w1); cfg_wpt_add(&w2); cfg_wpt_add(&w3);
    ui_show_mode(MD_WPTS, T); still("26_waypoints");
    key(UI_DOWN); key(UI_OK); still("27_waypoint");
    key(UI_BACK);

    ui_screen("pad", T); still("28_remote");
    PAD.mode = PAD_MOUSE; PAD.sx = 0.62f; PAD.sy = 0.31f;
    for(int i = 0; i < 14; i++) { PAD.px += 60 - i * 3; PAD.py += 10 + i * 4; ui_frame(T, false); T += 100; }
    PAD.vx = 812; PAD.vy = 406; PAD.btn = 1; PAD.t_click = T;
    ui_frame(T, false); save("29_pad_mouse");
    PAD.btn = 0; PAD.mode = PAD_OFF; PAD.sx = PAD.sy = 0;

    ui_show_mode(MD_READ, T);
    ui_go_cfg(CP_SUB, T);
    PAD.place[PAD_FREQ] = 4;
    key(UI_OK); ui_frame(T, false); save("30_freq_dial");
    /* the stick circling: the knob ring with its tail, then a click */
    PAD.knobbing = true;
    for(int i = 0; i < 6; i++) { PAD.knob_deg = 150.0f + (float)i * 9.0f; ui_frame(T, false); T += 40; }
    still("30b_freq_knob");
    PAD.t_knob = T; ui_frame(T, false); save("30c_freq_knob_click");
    PAD.knobbing = false; T += 1000;
    PAD.val[PAD_FREQ] = 315000000.0; PAD.ask = 2;
    ui_tick(T, true); still("31_freq_set");
    key(UI_BACK); key(UI_BACK);

    ui_show_mode(MD_NAP, T); still("32_sd_apps");
    key(UI_DOWN); key(UI_OK); still("33_nap_rows"); key(UI_BACK);
    ui_show_mode(MD_LOG, T); still("34_log");

    ui_show_mode(MD_STATUS, T); still("36_status");
    key(UI_BACK); still("35_settings");
    for(int i = 0; i < 8; i++) { ui_tick(T, true); T += 31000; s_batt -= 0.01f; }
    ui_show_mode(MD_POWER, T); still("37_power");
    ui_show_mode(MD_STORAGE, T); still("38_storage");
    ui_go_mode(MD_DEVICE, T); still("39_device");
    keys(UI_DOWN, 2); key(UI_RIGHT); still("40_fan_pending");
    key(UI_BACK);
    ui_go_mode(MD_DESK, T); still("41_desk_config"); key(UI_BACK);
    ui_go_mode(MD_ORDER, T); still("42_main_menu_order");
    keys(UI_DOWN, 2); key(UI_OK); key(UI_UP); still("43_order_move"); key(UI_OK);
    keys(UI_DOWN, 3); key(UI_RIGHT); still("43b_order_hidden"); key(UI_RIGHT);
    key(UI_BACK);
    ui_go_mode(MD_KEYMAP, T); still("44_buttons"); key(UI_BACK);
    ui_go_mode(MD_DEVICE, T); keys(UI_DOWN, 5); still("44b_device_uf2"); key(UI_OK); still("44c_uf2_none"); key(UI_BACK);
    ui_go_mode(MD_PINS, T); still("45_pins");
    keys(UI_DOWN, 9); key(UI_RIGHT); still("45b_pins_led_draft");
    key(UI_OK); still("45c_pins_set");
    keys(UI_DOWN, 2); key(UI_RIGHT); key(UI_RIGHT); still("45d_pins_button");
    key(UI_OK);
    keys(UI_UP, 9); key(UI_LEFT); key(UI_OK); still("45e_pins_pair_refused");
    key(UI_BACK);

    /* DRONES */
    ui_show_mode(MD_DRLIST, T); still("60_dr_idle");
    s_dr = true;
    {
        uint8_t m[4][25];
        /* 320 m north-east, a multirotor, its operator 150 m south-west */
        rid_basic(m[0], "1581F5FKD229400A1", 2);
        rid_loc(m[1], 2, V.lat + 0.00204, V.lon + 0.00272, 297, 85, 6.5, 40, 1.0);
        rid_sys(m[2], V.lat - 0.00095, V.lon - 0.00127);
        rid_self(m[3], "Roof survey");
        rid_send(1, false, -71, (const uint8_t (*)[25])m, 4);
        /* 1.2 km west in a Wi-Fi beacon, fast */
        rid_basic(m[0], "FIN87ASTRDGE12K", 1);
        rid_loc(m[1], 2, V.lat + 0.0006, V.lon - 0.0144, 330, 110, 14, 265, -2.5);
        rid_send(2, true, -84, (const uint8_t (*)[25])m, 2);
        /* an ID only, no position yet */
        rid_basic(m[0], "4B1C77E0", 2);
        rid_send(3, false, -90, (const uint8_t (*)[25])m, 1);
    }
    ui_show_mode(MD_DRLIST, T); still("61_dr_list");
    key(UI_OK); still("62_dr_drone");
    key(UI_BACK);
    ui_show_mode(MD_DRRADAR, T); still("63_dr_radar");
    key(UI_DOWN); still("63b_dr_radar_next");
    ui_go_cfg(CP_DRONE, T); still("64_dr_config"); key(UI_BACK);
    V.gps_fix = false;
    ui_show_mode(MD_DRRADAR, T); still("65_dr_radar_nofix");
    ui_show_mode(MD_DRLIST, T); still("66_dr_list_nofix");
    V.gps_fix = true;
    s_dr = false;

    ui_screen("pagers", T); still("70_pagers_empty");
    s_pages = 3;
    s_job = JOB_PAGERS;
    still("71_pagers_list");
    key(UI_DOWN); still("71_pagers_row_2_selected"); key(UI_UP);
    key(UI_OK); still("72_pager_detail");
    key(UI_DOWN); still("72_pager_scrolled");
    key(UI_BACK); key(UI_DOWN); key(UI_OK); still("72_pager_numeric");
    key(UI_BACK); key(UI_RIGHT); still("73_pagers_config");
    key(UI_LEFT); still("73_pagers_vhf");
    key(UI_LEFT); still("73_pagers_us_and_list");
    keys(UI_DOWN, 4); key(UI_LEFT); still("74_pagers_user_vhf");
    keys(UI_UP, 4); key(UI_LEFT); keys(UI_DOWN, 3); still("74_pagers_scan_list");
    key(UI_BACK);
    s_job = JOB_IDLE;
    ui_screen("meters", T); still("75_meters_empty");
    lr433_msg_t meter = {.proto = LR433_P_ERT_IDM, .id = "12345678", .consumption = 3051493,
                        .ert = {.valid = true, .type = 23, .version = 1, .interval_count = 82,
                                .num_intervals = LR433_ERT_INTERVALS, .tamper_counts = {0, 0, 1},
                                .outages = {1}, .async_count = 2, .tx_offset = 24}};
    for(unsigned i = 0; i < LR433_ERT_INTERVALS; i++)
        meter.ert.intervals[i] = (uint16_t)(2 + i * i % 17 + (i % 11 > 5 ? 15 : 0));
    const int64_t t0 = T / 1000;
    static const unsigned increments[] = {0, 20, 0, 68, 38, 20, 10, 0, 54};
    for(unsigned i = 0; i < sizeof(increments) / sizeof(increments[0]); i++) {
        meter.consumption += increments[i];
        lsm_receive(&s_meters, &meter, METER_CENTER, -76, 0, t0 - 1320 + (int64_t)i * 160);
    }
    meter = (lr433_msg_t){.proto = LR433_P_ERT_SCMPLUS, .id = "25910386", .consumption = 32107,
                         .ert = {.valid = true, .type = 11, .tamper = 0x0800}};
    lsm_receive(&s_meters, &meter, METER_CENTER, -84, 0, t0 - 65);
    meter = (lr433_msg_t){.proto = LR433_P_ERT_SCM, .id = "5150085", .consumption = 603,
                         .ert = {.valid = true, .type = 2, .physical = 1}};
    lsm_receive(&s_meters, &meter, METER_CENTER, -87, 0, t0 - 120);
    s_job = JOB_METERS;
    still("76_meters_list");
    key(UI_DOWN); still("76_meters_row_2_selected"); key(UI_UP);
    key(UI_OK); still("77_meter_detail");
    key(UI_RIGHT); still("77_meter_status");
    key(UI_BACK); key(UI_DOWN); key(UI_OK); still("77_meter_water_raw");
    key(UI_RIGHT); still("77_meter_water_tamper");
    key(UI_BACK); key(UI_RIGHT); still("78_meters_config"); key(UI_BACK);

    ui_show_mode(MD_METERS, T);
    key(UI_STOP);
    s_job = JOB_IDLE;
    ui_frame(T, true); save("79_stop_toast");
    key(UI_BACK);
    ui_frame(T, true); save("79_stop_dismissed");
    key(UI_BACK);
    still("79_stop_next_back");

    s_job = JOB_CENSUS;
    ui_show_mode(MD_READ, T);
    ui_frame(T, true); save("45_rf_hold");
    V.xt_floor = -65;
    V.xt_head = 16;
    V.xt_bursts = 23;
    for(unsigned i = 0; i < V.xt_head; i++) {
        V.xt[i].t = 20 + i * .52f + (i % 3) * .13f;
        V.xt[i].dur = i % 4 ? 25 : 185;
        V.xt[i].db = -63 + (int)(i * 17 % 27);
        V.xt[i].over_floor = V.xt[i].db - V.xt_floor;
    }
    ui_show_mode(MD_BURSTS, T); still("sub-bursts");
    V.xt_head = 0;
    still("sub-bursts-empty");
    s_job = JOB_IDLE;
    key(UI_BACK); still("sub-app-bursts");
    ui_go_cfg(CP_DEVICE, T);
    key(UI_DOWN); still("sound-passive");
    key(UI_RIGHT); still("sound-active");
    keys(UI_DOWN, 4); still("sound-test-tone");
    key(UI_OK); ui_frame(T, true); save("sound-test-no-pin");
    ui_key(UI_HOME, T); still("46_desk_after");
    cfg_flush();
    puts("ok");
    return 0;
}
