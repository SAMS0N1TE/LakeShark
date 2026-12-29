/* Production LINK renderer, simulated worker snapshot; no radio or audio. */
#include "esp_timer.h"
#include "ls_ble_heard.h"
#include "ls_rterm_log.h"
#include "ls_wireless.h"
#include "ls_fetch.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* LSSIM_HEAP=1: an allocator that has been busy for a few minutes, for DIAG. */
#include "esp_heap_caps.h"
#include "core/ls_vitals.h"
extern size_t (*ls_shim_heap_report)(unsigned caps, int which);
static unsigned s_heap_tick;
static size_t sim_heap(unsigned caps, int which)
{
    const unsigned t = s_heap_tick, app = (t / 31) % 3;       /* apps open and close */
    const size_t wob = (t * 7919u % 13u) * 192u;
    if (caps & MALLOC_CAP_SPIRAM) return which == 2 ? 17800000 : (which ? 14600000 : 19400000) - app * 1300000 - wob * 64;
    const size_t f = 92000 - app * 17000 - wob;
    if (caps & MALLOC_CAP_DMA) return which == 2 ? 31000 : which ? f / 3 : f * 2 / 3;
    return which == 2 ? 48600 : which ? f / 2 - (t / 47 % 2) * 6000 : f;
}
__attribute__((constructor)) static void sim_heap_seed(void)
{
    if (!getenv("LSSIM_HEAP")) return;
    ls_shim_heap_report = sim_heap;
    for (int i = 1; i <= 128; i++) { s_heap_tick++; ls_vitals_tick((int64_t)i * 10000000); }
}

/* The square board is an American one here; LSSIM_UNITS=m shows it in metres. */
#include "ls_slide.h"
bool __real_ls_units_imperial(void);
bool __wrap_ls_units_imperial(void);
bool __wrap_ls_units_imperial(void) { return ls_tui_is_square() && !getenv("LSSIM_UNITS") ? true : __real_ls_units_imperial(); }

/* LSSIM_LAPS=1: four store apps on the board's card. */
#include "ls_lap.h"
const ls_lap_info_t *__wrap_ls_lap_at(int i);
const ls_lap_info_t *__wrap_ls_lap_at(int i)
{
    static const ls_lap_info_t APP[] = {
        { .manifest = { .id = "pinball", .name = "PINBALL", .sub = "flip & tilt", .version = "1.2" }, .size = 22528 },
        { .manifest = { .id = "net_diag", .name = "NET DIAG", .sub = "ping trace dns", .version = "1.0" }, .size = 22016 },
        { .manifest = { .id = "dice", .name = "DICE", .sub = "tilt & roll", .version = "2.0" }, .size = 16384 },
        { .manifest = { .id = "meshtastic", .name = "MESHTASTIC", .sub = "be a Meshtastic node", .version = "1.0" }, .size = 314368 },
    };
    return getenv("LSSIM_LAPS") && i >= 0 && i < 4 ? &APP[i] : NULL;
}

/* LSSIM_NFC=card or part: a Classic 1K on the reader, read or half way. */
#include "ls_nfc_suite.h"
void __real_ls_nfc_suite_snapshot(ls_nfc_suite_status_t *out);
bool __real_ls_nfc_suite_block(unsigned block, uint8_t out[16], uint16_t *known);
void __wrap_ls_nfc_suite_snapshot(ls_nfc_suite_status_t *out)
{
    const char *env = getenv("LSSIM_NFC");
    if (!env) { __real_ls_nfc_suite_snapshot(out); return; }
    const bool part = !strcmp(env, "part"), big = !strcmp(env, "4k");
    memset(out, 0, sizeof(*out));
    memcpy(out->uid, "\x3A\x7F\x10\xC4", 4);
    out->identified = true; out->uid_len = 4;
    out->sak = big ? 0x18 : 0x08; out->atqa = big ? 2 : 4; out->sectors = big ? 40 : 16; out->blocks = big ? 256 : 64;
    out->busy = out->reading = part;
    const unsigned at = part ? 29 : out->blocks;
    for (unsigned b = 0; b < out->blocks; b++) {
        const unsigned sector = b < 128 ? b / 4 : 32 + (b - 128) / 16;
        out->block_state[b] = b > at ? LS_CARD_UNREAD : b == at ? LS_CARD_ACTIVE : sector == 5 ? LS_CARD_AUTH_FAILED : b == 34 ? LS_CARD_ERROR : LS_CARD_READ;
        if (out->block_state[b] == LS_CARD_READ) { out->read_blocks++; out->sector_keys[sector] = sector % 3 ? 3 : 1; }
    }
    snprintf(out->status, sizeof(out->status), part ? "Reading sector 7 with key A" : "Read %u of %u blocks", out->read_blocks, out->blocks);
}
bool __wrap_ls_nfc_suite_block(unsigned block, uint8_t out[16], uint16_t *known)
{
    if (!getenv("LSSIM_NFC")) return __real_ls_nfc_suite_block(block, out, known);
    static const uint8_t TRAIL[16] = {0, 0, 0, 0, 0, 0, 0xFF, 0x07, 0x80, 0x69, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    ls_nfc_suite_status_t s;
    __wrap_ls_nfc_suite_snapshot(&s);
    if (block >= s.blocks || s.block_state[block] != LS_CARD_READ) { *known = 0; return true; }
    if (block % 4 == 3) { memcpy(out, TRAIL, 16); *known = 0xFFC0; return true; }
    snprintf((char *)out, 16, block == 1 ? "LAKE TRAIL PASS" : "row %u", block);
    *known = 0xFFFF;
    return true;
}

static ls_wireless_snapshot_t s_model;
static bool s_seeded;

static void connection(const char *ssid)
{
    const bool up = ssid && *ssid;
    s_model.wifi_connected = s_model.wifi_signal = up;
    s_model.wifi_rssi = s_model.channel = 0;
    for (int i = 0; up && i < s_model.ap_count; ++i)
        if (!strcmp(ssid, s_model.aps[i].ssid)) {
            s_model.wifi_rssi = s_model.aps[i].rssi;
            s_model.channel = s_model.aps[i].channel;
            break;
        }
    snprintf(s_model.ssid, sizeof(s_model.ssid), "%s", up ? ssid : "");
    snprintf(s_model.ip, sizeof(s_model.ip), "%s", up ? "192.168.1.42" : "");
    snprintf(s_model.wifi_status, sizeof(s_model.wifi_status), "%s%s",
             up ? "Connected: " : "Disconnected", s_model.ssid);
}

static void seed(void)
{
    if (s_seeded) return;
    s_seeded = true;
    s_model.wifi_available = true;
    s_model.now_ms = s_model.scan_ms = 60000;
    s_model.scan_revision = 1;
    s_model.saved_count = 8;
    s_model.ap_count = 12;
    snprintf(s_model.message, sizeof(s_model.message), "2 networks saved");
    const char *env = getenv("LSSIM_WIFI");      /* none: the add-on is not on the board */
    if (env && !strcmp(env, "none")) {
        s_model.no_module = true;
        s_model.wifi_available = s_model.wifi_connected = s_model.wifi_signal = false;
        s_model.ap_count = 0;
        return;
    }
    for (int i = 0; i < 8; ++i)
        snprintf(s_model.saved[i], 33, i == 0 ? "Home Net" : i == 1 ? "Office Net" : "Saved site %d", i);
    for (int i = 0; i < 12; ++i) {
        snprintf(s_model.aps[i].ssid, 33, i == 0 ? "Home Net" : i == 1 ? "Office Net" : "Nearby %d", i);
        s_model.aps[i].rssi = -42 - i * 4;
        static const int CH[12] = { 6, 1, 11, 6, 1, 11, 4, 36, 9, 149, 1, 6 };
        s_model.aps[i].channel = CH[i];
        s_model.aps[i].secure = i != 3;
        s_model.aps[i].saved = i < 2;
    }
    connection(getenv("LSSIM_STORE_OFFLINE") ? NULL : s_model.aps[0].ssid);
    if (!s_model.wifi_connected) return;
    for (int i = 0; i < 60; ++i)
        ls_wireless_history_push(&s_model.history, i * 1000, i > 50 ? -42 - i % 5 : i > 20 ? -58 - i * 7 % 11 : -74 + i * 5 % 9,
                                true, 0, false, false, 0, 0);
}

/* STORE and LINK must agree even after a simulated JOIN or LEAVE. */
bool ls_fetch_online(void) { seed(); return s_model.wifi_connected; }

/* LSSIM_WIFI_SCANS=N: N scans ten seconds apart, one a frame, levels wandering as a
   walk through a building moves them. LSSIM_BLE=1: a room of made-up devices
   advertising. LSSIM_RTERM_CLIENT: traffic on the remote doors. */
static void air(void)
{
    static int done;
    static const int BASE[12] = { -46, -58, -61, -55, -72, -67, -80, -63, -84, -70, -77, -88 };
    static const char *const NAME[12] = { "Home Net", "Office Net", "Harbor Cafe", "printer-4f", "Marina Guest", "Lot 7", "Dock Cam", "Home Net 5G", "RV-22", "Boathouse", "Ranger Station", "Pier Wi-Fi" };
    const char *n = getenv("LSSIM_WIFI_SCANS");
    if (!n || done >= atoi(n)) return;
    for (int i = 0; i < 12; i++) {
        snprintf(s_model.aps[i].ssid, 33, "%s", NAME[i]);
        s_model.aps[i].rssi = BASE[i] + (int)(9 * sin(done * 0.17 + i * 1.3) + 3 * sin(done * 1.9 + i));
    }
    s_model.scan_revision++;
    s_model.now_ms += 10000;
    s_model.scan_ms = s_model.now_ms;
    done++;
}
static void room(void)
{
    static const struct { const char *name; int rssi; uint16_t company, look; float turn; } D[] = {
        { "K380 Keyboard", -48, 0x006d, 0x03c1, 0.2f }, { "Trail Watch", -57, 0x0087, 0x00c0, 0.9f },
        { "", -63, 0x004c, 0, 0.5f }, { "Dock Speaker", -69, 0x009e, 0x0840, 0.3f }, { "", -74, 0x0006, 0, 0.7f },
        { "Tire Front L", -79, 0x0100, 0, 0.4f }, { "", -82, 0x00e0, 0, 1.1f }, { "Thermo 12", -71, 0xec88, 0x0300, 0.6f },
        { "", -88, 0x0075, 0, 0.8f }, { "Bike Light", -91, 0x0601, 0, 0.35f } };
    if (getenv("LSSIM_BT_OFF")) {
        extern bool settings_get_ble_at_boot(void);
        s_model.bt_available = true;
        s_model.bt_running = settings_get_ble_at_boot();
        return;
    }
    if (!getenv("LSSIM_BLE")) return;
    s_model.bt_available = s_model.bt_running = true;
    const int64_t now = esp_timer_get_time();
    const double t = now / 1e6;
    for (unsigned i = 0; i < sizeof(D) / sizeof(D[0]); i++) {
        const uint8_t a[6] = { (uint8_t)(0x31 + i * 23), (uint8_t)(0x9c - i * 7), 0x5e, 0x1a, (uint8_t)(0x40 + i), 0xc4 };
        const int lv = D[i].rssi + (int)(7 * sin(t * D[i].turn * 0.35 + i) + 2 * sin(t * 5 + i * 2));
        ls_ble_heard_note(a, D[i].name, (int)strlen(D[i].name), lv, now);
        const uint8_t ad[] = { 3, 0xff, (uint8_t)D[i].company, (uint8_t)(D[i].company >> 8), 3, 0x19, (uint8_t)D[i].look, (uint8_t)(D[i].look >> 8) };
        ls_ble_heard_note_ad(a, ad, D[i].look ? 8 : 4);
        ls_ble_heard_note_type(a, D[i].name[0] ? 0 : 1);
    }
}
static void doors(void)
{
    static bool begun;
    if (!getenv("LSSIM_RTERM_CLIENT")) return;
    const uint32_t phone = 0x2901a8c0, laptop = 0x3301a8c0, pc = 0x2801a8c0;
    if (!begun) {
        begun = true;
        ls_rterm_log_refused(LS_RDOOR_WEB, phone);
        ls_rterm_log_who(LS_RDOOR_SSH, true, laptop); ls_rterm_log_who(LS_RDOOR_SSH, false, 0);
    }
    ls_rterm_log_who(LS_RDOOR_WEB, true, phone);
    ls_rterm_log_who(LS_RDOOR_TERM, true, pc);
    const double t = esp_timer_get_time() / 1e6;
    ls_rterm_log_out(LS_RDOOR_WEB, (uint32_t)(900 + 700 * sin(t * 0.4) + 2200 * (sin(t * 0.9) > 0.8)));
    ls_rterm_log_out(LS_RDOOR_TERM, (uint32_t)(260 + 200 * sin(t * 0.7)));
    if (sin(t * 0.9) > 0.8) ls_rterm_log_in(LS_RDOOR_WEB, 58, 0, 1);
    if (sin(t * 0.5) > 0.9) ls_rterm_log_in(LS_RDOOR_TERM, 3, 1, 0);
}

void ls_wireless_get(ls_wireless_snapshot_t *out) { seed(); air(); room(); doors(); *out = s_model; }
void ls_wireless_set_active(bool active) { (void)active; seed(); }
void ls_wireless_find_ble(bool active) { (void)active; }
void ls_wireless_observe(bool active) { (void)active; }
bool ls_wireless_request(ls_wireless_op_t op, const char *ssid, const char *pass)
{
    (void)pass;
    seed();
    if (s_model.wifi_available) {
        if (op == LS_WIRELESS_LEAVE) connection(NULL);
        if (op == LS_WIRELESS_JOIN && ssid) connection(ssid);
        if (op == LS_WIRELESS_SAVED && s_model.saved_count)
            connection(ssid && *ssid ? ssid : s_model.saved[0]);
    }
    if (op == LS_WIRELESS_FORGET && ssid) {
        for (int i = 0; i < s_model.saved_count; ++i) {
            if (strcmp(ssid, s_model.saved[i])) continue;
            for (int j = i; j + 1 < s_model.saved_count; ++j)
                memcpy(s_model.saved[j], s_model.saved[j + 1], 33);
            s_model.saved_count--;
            break;
        }
    }
    snprintf(s_model.message, sizeof(s_model.message), "Simulated request %d%s%s",
             op, ssid ? ": " : "", ssid ? ssid : "");
    return true;
}

static bool rid_started;
void ls_wireless_rid_request(bool on) { rid_started=on; }
bool ls_wireless_lent(char who[32], int64_t *since) {
    const char *state=getenv("LSSIM_RID_RX"),*name=getenv("LSSIM_LENT_TO");
    snprintf(who,32,"%s",name?name:"SPECTRE"); *since=esp_timer_get_time()-134000000;
    return state && atoi(state)==LS_RID_RX_LENT;
}
ls_rid_rx_t ls_wireless_rid_status(void) {
    const char *state=getenv("LSSIM_RID_RX");
    if(state) return (ls_rid_rx_t)atoi(state);
    return rid_started || getenv("LSSIM_RID")?LS_RID_RX_LISTENING:LS_RID_RX_OFF;
}
