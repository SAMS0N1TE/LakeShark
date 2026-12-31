

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_mesh.h"

/* ---------------------------------------------------------------- stats -- */

static ls_mesh_stats_t s_stats = {
    .running = true,
    .receiving = true,
    .tx_enabled = false,
    .rx_packets = 412,
    .tx_packets = 37,
    .last_rssi = -92.0f,
    .last_snr = 8.5f,
    .self_id = "62E29FE68B1A3DC9",
};

/* LSSIM_NO_LORA=1: nothing in the socket, so it never ran. */
static bool no_lora(void) { return getenv("LSSIM_NO_LORA") != NULL; }
void ls_mesh_get_stats(ls_mesh_stats_t *o) { if (o) { *o = s_stats; if (no_lora()) *o = (ls_mesh_stats_t){0}; } }
bool ls_mesh_listen_only(void) { return getenv("LSSIM_W16") != NULL; }
bool ls_mesh_running(void) { return s_stats.running && !no_lora(); }
/* The sim has MeshCore only: nothing holds the chip. */
void ls_mesh_radio_front(bool on) { (void)on; }
static int s_primary;
int ls_mesh_primary(void) { return s_primary; }
esp_err_t ls_mesh_set_primary(int p) { s_primary = p ? 1 : 0; return ESP_OK; }
bool ls_mesh_tx_enabled(void) { return s_stats.tx_enabled; }
void ls_mesh_set_tx(bool on) { s_stats.tx_enabled = on; }
esp_err_t ls_mesh_start(void) { s_stats.running = true; return 0; }
esp_err_t ls_mesh_stop(void) {
    if (getenv("LSSIM_MESH_STOP_FAIL")) return ESP_ERR_INVALID_STATE;
    s_stats.running = false; s_stats.tx_enabled = false; s_stats.receiving = false; return ESP_OK;
}
esp_err_t ls_mesh_advertise(void) {
    if (!s_stats.running) return ESP_ERR_INVALID_STATE;
    if (!s_stats.tx_enabled) return ESP_ERR_NOT_ALLOWED;
    fprintf(stderr, "mesh-stub advert queued\n"); return ESP_OK;
}
void ls_mesh_boot(void) { }
void ls_mesh_diagnostics(void) { }

static char s_name[LS_MESH_PEER_NAME] = "SHARK";
const char *ls_mesh_name(void) { return s_name; }
esp_err_t ls_mesh_set_name(const char *n)
{
    if (n) snprintf(s_name, sizeof(s_name), "%s", n);
    return 0;
}

/* ---------------------------------------------------------------- peers -- */

static const ls_mesh_peer_t PEERS[] = {
    { .id = "A41F09D7C2B8E350", .name = "NORTH",
      .type = LS_MESH_ROLE_REPEATER, .has_loc = true,
      .lat_e6 = 40918961, .lon_e6 = -73760500,
      .first_heard = 41200, .last_heard = 44380, .adverts = 61,
      .rssi = -74.0f, .snr = 11.2f },
    /* A real public key on one of them, because the node page prints all 32
       bytes and a peer of zeros renders sixty-four noughts, which is exactly
       the wrong thing to check a wrapped hex dump against. */
    { .id = "17BC5E90A3D46F82", .name = "N0CALL",
      .pub_key = { 0x17, 0xbc, 0x5e, 0x90, 0xa3, 0xd4, 0x6f, 0x82,
                   0x11, 0x4c, 0x09, 0xe7, 0x5a, 0x30, 0xd8, 0x6b,
                   0xf2, 0x28, 0x91, 0x40, 0xcd, 0x77, 0x3e, 0xa5,
                   0x06, 0xbb, 0x1f, 0x94, 0x62, 0xe0, 0x8d, 0x53 },
      .type = LS_MESH_ROLE_CHAT, .has_loc = true,
      .lat_e6 = 40901993, .lon_e6 = -73747800,
      .first_heard = 42010, .last_heard = 44361, .adverts = 24,
      .rssi = -88.0f, .snr = 7.4f },
    { .id = "0C3D82A5619FE7B4", .name = "HARBOR ROOM",
      .type = LS_MESH_ROLE_ROOM, .has_loc = false,
      .first_heard = 40118, .last_heard = 44290, .adverts = 88,
      .rssi = -81.0f, .snr = 9.1f },
    { .id = "9E7A410B6C25D3F8", .name = "",
      .type = LS_MESH_ROLE_CHAT, .has_loc = false,
      .first_heard = 44201, .last_heard = 44244, .adverts = 2,
      .rssi = -113.0f, .snr = -6.5f },
    { .id = "3B60F1D8492AC7E5", .name = "WEIR TEMP",
      .type = LS_MESH_ROLE_SENSOR, .has_loc = true,
      .lat_e6 = 40889293, .lon_e6 = -73769300,
      .first_heard = 39004, .last_heard = 44118, .adverts = 142,
      .rssi = -97.0f, .snr = 2.8f },
    { .id = "D5824C7E30F91BA6", .name = "MOBILE-7",
      .type = LS_MESH_ROLE_CHAT, .has_loc = true,
      .lat_e6 = 40933743, .lon_e6 = -73710600,
      .first_heard = 43880, .last_heard = 44002, .adverts = 9,
      .rssi = -104.0f, .snr = -1.2f },
};
#define N_PEERS ((int)(sizeof(PEERS) / sizeof(PEERS[0])))

bool lssim_is_empty(void);

/* LSSIM_MESH_FILL: every peer slot and every message slot used, for the
   lists that have to scroll. */
static bool fill(void) { return getenv("LSSIM_MESH_FILL") != NULL; }
static int n_peers(void) { return fill() ? LS_MESH_MAX_PEERS : N_PEERS; }

static void copy_peer(int rank, ls_mesh_peer_t *out)
{
    *out = PEERS[rank % N_PEERS];
    if (rank >= N_PEERS) {
        out->id[15] = "0123456789ABCDEF"[rank & 15];
        snprintf(out->name, sizeof(out->name), "NODE %02d", rank + 1);
        out->last_heard -= (uint32_t)rank * 60u;
    }
    extern double lssim_map_scene_coord(double,bool);
    out->lat_e6=(int32_t)(lssim_map_scene_coord(out->lat_e6/1e6,true)*1e6);
    out->lon_e6=(int32_t)(lssim_map_scene_coord(out->lon_e6/1e6,false)*1e6);
    out->first_heard += ls_mesh_now() - 44382u;
    out->last_heard += ls_mesh_now() - 44382u;
}

int ls_mesh_peers(ls_mesh_peer_t *out, int max)
{
    if (getenv("LSSIM_MESH_STALLED")) abort();
    return ls_mesh_peers_snapshot(out, max);
}

int ls_mesh_peers_snapshot(ls_mesh_peer_t *out, int max)
{
    if (getenv("LSSIM_MESH_STALLED")) {
        extern int64_t esp_timer_get_time(void);
        static int64_t start;
        if(!start) { start=esp_timer_get_time();puts("peer snapshot held"); }
        if(esp_timer_get_time()-start < 500000) return -1;
    }
    if (getenv("LSSIM_MESH_EMPTY")) return 0;
    if (lssim_is_empty()) return 0;
    int n = (max < n_peers()) ? max : n_peers();
    for (int i = 0; i < n; i++) copy_peer(i, &out[i]);
    return n;
}

uint32_t ls_mesh_now(void) { return 1757000000u; }

bool ls_mesh_peer_at(int rank, ls_mesh_peer_t *out)
{
    if (rank < 0 || rank >= n_peers() || !out) return false;
    copy_peer(rank, out);
    return true;
}

/* The backend takes the whole 64-character key and nothing shorter, so the
   stub refuses the same way, and says what it was given: the MESH tests
   read these lines to see what a tap would have done on the board. */
esp_err_t ls_mesh_add_contact(const char *hex, const char *name)
{
    (void)name;
    const bool ok = hex && strlen(hex) == 64;
    fprintf(stderr, "mesh-stub add_contact %s %s\n", hex ? hex : "-",
            ok ? "ok" : "refused");
    return ok ? 0 : ESP_ERR_INVALID_SIZE;
}

/* --------------------------------------------------------------- events -- */

/* N0CALL gets a run of its own, walking from -71 down to -88.

   The node detail page draws a signal history from this log, and a fixture
   with two frames per node renders "no trend yet" on every node - which is
   the one thing that layout cannot be checked against. A node whose signal
   is collapsing is what the chart exists to show, so one node in the fixture
   is doing it. */
static const ls_mesh_event_t EVENTS[] = {
    { 44380, LS_MESH_EV_ADVERT, "A41F09D7C2B8E350", -74.0f, 11.2f, 96 },
    { 44372, LS_MESH_EV_RX,     "17BC5E90A3D46F82", -88.0f,  7.4f, 61 },
    { 44366, LS_MESH_EV_TX,     "",                   0.0f,  0.0f, 48 },
    { 44361, LS_MESH_EV_ADVERT, "17BC5E90A3D46F82", -86.0f,  7.9f, 96 },
    { 44350, LS_MESH_EV_RX,     "17BC5E90A3D46F82", -83.0f,  8.4f, 44 },
    { 44341, LS_MESH_EV_RX,     "17BC5E90A3D46F82", -79.0f,  9.6f, 51 },
    { 44333, LS_MESH_EV_ADVERT, "17BC5E90A3D46F82", -75.0f, 10.4f, 96 },
    { 44320, LS_MESH_EV_RX,     "17BC5E90A3D46F82", -71.0f, 11.8f, 38 },
    { 44344, LS_MESH_EV_ERR,    "",                -119.0f, -9.0f,  0 },
    { 44290, LS_MESH_EV_RX,     "0C3D82A5619FE7B4", -81.0f,  9.1f, 74 },
    { 44244, LS_MESH_EV_ADVERT, "9E7A410B6C25D3F8",-113.0f, -6.5f, 96 },
    { 44201, LS_MESH_EV_RX,     "9E7A410B6C25D3F8",-111.0f, -5.9f, 33 },
    { 44118, LS_MESH_EV_RX,     "3B60F1D8492AC7E5", -97.0f,  2.8f, 22 },
    { 44002, LS_MESH_EV_ADVERT, "D5824C7E30F91BA6",-104.0f, -1.2f, 96 },
};
#define N_EVENTS ((int)(sizeof(EVENTS) / sizeof(EVENTS[0])))

int ls_mesh_events(ls_mesh_event_t *out, int max)
{
    int n = (max < N_EVENTS) ? max : N_EVENTS;
    for (int i = 0; i < n; i++) { out[i] = EVENTS[i]; out[i].t += ls_mesh_now() - 44382u; }   /* the peers' clock */
    return n;
}

uint32_t ls_mesh_event_seq(void) { return 1174; }

/* ------------------------------------------------------------- messages -- */

static const ls_mesh_msg_t MSGS[] = {
    { 44120, false, false, "", LS_MSG_IN,      0, "NORTH: repeater is up on the hill again", 0 },
    { 44166, true,  false, "", LS_MSG_HEARD,   3, "SHARK: copy, hearing you at -74", 0 },
    { 44203, false, false, "", LS_MSG_IN,      0, "N0CALL: anyone near the dam this afternoon", 0 },
    { 44255, true,  false, "", LS_MSG_SENT,    0, "SHARK: heading that way around four", 0 },
    { 44301, false, false, "", LS_MSG_IN,      0, "HARBOR ROOM: net at 1900 local, usual channel", 0 },
    { 44340, true,  true,  "17BC5E90A3D46F82", LS_MSG_ACKED, 0, "SHARK: bringing the handheld", 0 },
    { 44366, true,  false, "", LS_MSG_SENDING, 0, "SHARK: testing the new firmware now", 0 },
};
#define N_MSGS ((int)(sizeof(MSGS) / sizeof(MSGS[0])))

/* LSSIM_MESH_LAST=dm or =chan ends the feed with a private message - a DM
   from N0CALL, or one on the LAKE channel - for the reply-routing tests. */
static const ls_mesh_msg_t LAST_DM =
    { 44370, false, true, "17BC5E90A3D46F82", LS_MSG_IN, 0,
      "N0CALL: are you on the lake today", 0 };
static const ls_mesh_msg_t LAST_CHAN =
    { 44370, false, false, "", LS_MSG_IN, 0,
      "HARBOR ROOM: net moved to 2000", 1 };

int ls_mesh_messages(ls_mesh_msg_t *out, int max)
{
    if (getenv("LSSIM_MESH_EMPTY")) return 0;
    int n = (max < N_MSGS) ? max : N_MSGS;
    for (int i = 0; i < n; i++) out[i] = MSGS[i];
    if (fill()) {
        /* Older chatter ahead of the fixture, numbered oldest first. */
        const int extra = (max < LS_MESH_MAX_MSGS ? max : LS_MESH_MAX_MSGS) - n;
        for (int i = n - 1; i >= 0; i--) out[i + extra] = out[i];
        for (int i = 0; i < extra; i++) {
            out[i] = (ls_mesh_msg_t){ .t = 43000u + (uint32_t)i * 40u, .state = LS_MSG_IN };
            snprintf(out[i].text, sizeof(out[i].text), "NORTH: earlier message %02d", i + 1);
        }
        n += extra;
    }
    const char *last = getenv("LSSIM_MESH_LAST");
    if (last && n < max) {
        if (!strcmp(last, "dm"))   out[n++] = LAST_DM;
        if (!strcmp(last, "chan")) out[n++] = LAST_CHAN;
        if (!strcmp(last, "long")) {
            ls_mesh_msg_t m = {.t = 44370, .state = LS_MSG_IN};
            snprintf(m.text, sizeof(m.text), "NORTH: %s", "A long incoming message keeps every protocol byte in history and wraps across the feed so the end remains readable in both postures. FINALTAIL");
            out[n++] = m;
        }
    }
    /* On the same clock as the peers: the fixture's times are seconds before
       "now", so a message reads as minutes old and has a time of day. */
    for (int i = 0; i < n; i++) out[i].t += ls_mesh_now() - 44382u;
    return n;
}

uint32_t ls_mesh_incoming_seq(void) { return 0; }
uint32_t ls_mesh_msg_seq(void) { return 208; }

esp_err_t ls_mesh_send_text_on(int chan, const char *t)
{
    if (!s_stats.running) return ESP_ERR_INVALID_STATE;
    if (!s_stats.tx_enabled) return ESP_ERR_NOT_ALLOWED;
    fprintf(stderr, "mesh-stub send_on %d %s\n", chan, t ? t : "");
    return 0;
}
esp_err_t ls_mesh_send_text(const char *t) { return ls_mesh_send_text_on(0, t); }
esp_err_t ls_mesh_send_dm(int peer_index, const char *t)
{
    (void)peer_index; (void)t;
    return 0;
}

/* The GPS screen reports how many nodes were met on a walk. The
   simulator has a peer fixture and no sighting log, so the honest answer is
   none - which is also the layout worth rendering, because a fresh board
   shows exactly that. */
int ls_mesh_sightings(void) { return 0; }
bool ls_mesh_sight_clear(void) { return false; }

bool ls_mesh_peer_known(const char *id)
{
    if (!id || !*id) return false;
    if (lssim_is_empty()) return false;
    for (int i = 0; i < N_PEERS; i++)
        if (!strcmp(PEERS[i].id, id)) return true;
    return false;
}

esp_err_t ls_mesh_send_dm_id(const char *id, const char *t)
{
    fprintf(stderr, "mesh-stub send_dm %s %s\n", id ? id : "-", t ? t : "");
    return ls_mesh_peer_known(id) ? 0 : -1;
}

/* ---------------------------------------------------------------- radio -- */

static ls_mesh_radio_t s_radio = {
    .freq_hz = 910525000u,
    .sf = 11,
    .bw_hz = 250000u,
    .power_dbm = 20,
    .cr = 5,
    .sync_word = 0x12,
    .crc_on = 1,
    .advert_secs = 300,
    .advert_boot = 1,
    .role = LS_MESH_ROLE_CHAT,
    .repeat = 0,
    .share_loc = 1,
    .lat_e6 = 40904700,
    .lon_e6 = -73756700,
};

void ls_mesh_get_radio(ls_mesh_radio_t *o) { if (o) { *o = s_radio; if (no_lora()) *o = (ls_mesh_radio_t){0}; } }
esp_err_t ls_mesh_set_radio(const ls_mesh_radio_t *c) { if (c) s_radio = *c; return 0; }

static int s_band = LS_MESH_BAND_US915;
int ls_mesh_band_current(void) { return s_band; }
esp_err_t ls_mesh_set_band(int b) { s_band = b; return 0; }
const char *ls_mesh_band_name(int band)
{
    switch (band) {
    case LS_MESH_BAND_US915: return "US915";
    case LS_MESH_BAND_EU868: return "EU868";
    default: return "?";
    }
}

/* -------------------------------------------------------------- channels -- */

/* Slot 0 fixed, one named channel with a key, and two empty - so the page
   draws a used row, a fixed row and an empty row all at once. */
static ls_mesh_chan_t s_chans[LS_MESH_MAX_CHANNELS] = {
    { .name = "public", .psk = "izOH6cXN6mrJ5e26oRXNcg==", .fixed = true },
    { .name = "LAKE", .psk = "OcJ1Y2VzZm9yTGFrZVNoYXJrMTIzNDU2Nzg5MA==", .fixed = false },
    { .name = "", .psk = "", .fixed = false },
    { .name = "", .psk = "", .fixed = false },
};
static int s_chan_active = 0;

int ls_mesh_channels(ls_mesh_chan_t *out, int max)
{
    int n = (max < LS_MESH_MAX_CHANNELS) ? max : LS_MESH_MAX_CHANNELS;
    for (int i = 0; i < n; i++) out[i] = s_chans[i];
    return n;
}
int ls_mesh_channel_active(void) { return s_chan_active; }
esp_err_t ls_mesh_set_channel_active(int i)
{
    if (i >= 0 && i < LS_MESH_MAX_CHANNELS) s_chan_active = i;
    return 0;
}
esp_err_t ls_mesh_set_channel(int idx, const char *name, const char *psk)
{
    if (idx <= 0 || idx >= LS_MESH_MAX_CHANNELS) return 0;
    if (name) snprintf(s_chans[idx].name, sizeof(s_chans[idx].name), "%s", name);
    if (psk)  snprintf(s_chans[idx].psk,  sizeof(s_chans[idx].psk),  "%s", psk);
    return 0;
}

static bool s_auto_listen = true, s_auto_tx = false;
bool ls_mesh_auto_listen(void) { return s_auto_listen; }
bool ls_mesh_auto_tx(void) { return s_auto_tx; }
esp_err_t ls_mesh_set_auto(bool l, bool t) { s_auto_listen = l; s_auto_tx = t; return 0; }

/* ---------------------------------------------------------------- scope -- */

int ls_mesh_scope(float *out, int max)
{
    const int n = (max < LS_MESH_SCOPE_N) ? max : LS_MESH_SCOPE_N;
    for (int i = 0; i < n; i++) {
        float v = -118.0f + (float)((i * 37) % 7);      /* floor, textured  */
        if (i > 18 && i < 30) v = -84.0f + (float)((i * 13) % 9);
        if (i > 52 && i < 61) v = -71.0f + (float)((i * 11) % 5);
        if (i > 70 && i < 76) v = -128.0f;              /* our own transmit */
        out[i] = v;
    }
    return n;
}

/* --------------------------------------------------------------- airtime -- */

bool ls_lora_rx_no_crc(void) { return false; }
uint32_t ls_lora_airtime_ms(int len)
{
    if (len < 0 || !s_radio.bw_hz) return 0;
    const uint32_t sf = s_radio.sf;

    uint64_t ts_us = ((uint64_t)(1u << sf) * 1000000ull) / s_radio.bw_hz;
    uint32_t sym_ms = (uint32_t)(ts_us / 1000);
    int de  = sym_ms >= 16 ? 1 : 0;
    int crc = s_radio.crc_on ? 1 : 0;

    int num = 8 * len - 4 * (int)sf + 28 + 16 * crc;
    int den = 4 * ((int)sf - 2 * de);
    int ceil_term = den > 0 ? (num + den - 1) / den : 0;
    if (ceil_term < 0) ceil_term = 0;
    const int payload_symb = 8 + ceil_term * (int)s_radio.cr;

    const uint64_t preamble_us = ts_us * 8 + (ts_us * 425) / 100;
    const uint64_t payload_us  = ts_us * (uint64_t)payload_symb;
    return (uint32_t)((preamble_us + payload_us + 999) / 1000);
}

/* The radio lease, and the LoRa sweep behind it.

   The simulator has no SX1262, so the honest answer to "can this source
   run" is no - which is exactly what the FALLS strip has to draw well: a
   chip for a radio that is not fitted, dim, saying so when tapped. Faking a
   working sweep here would mean the one layout nobody could check on the
   board is the one the simulator never renders. */
static bool s_mesh_hold;
bool ls_mesh_radio_hold(bool on) { s_mesh_hold = on; return true; }
bool ls_mesh_radio_held(void) { return s_mesh_hold; }
bool ls_mesh_radio_hold_bg(bool on) { (void)on; return true; }
bool ls_mesh_radio_wanted(void) { return false; }
bool ls_mesh_radio_bg(void) { return false; }
void ls_mesh_radio_block(bool on) { (void)on; }
bool ls_mesh_radio_blocked(void) { return false; }

bool ls_lora_present(void) { return getenv("LSSIM_LRIQ") != NULL || getenv("LSSIM_LR_FALLS") != NULL; }   /* the sim's LR I/Q stand-in */
#include "ls_lora_lr20xx.h"
/* What is in the socket: an LR2021, or nothing with LSSIM_NO_LORA=1. */
ls_lora_chip_t ls_lora_fitted(void) { return getenv("LSSIM_NO_LORA") ? LS_LORA_CHIP_NONE : LS_LORA_CHIP_LR20XX; }
const char *ls_lora_fitted_name(void) { return getenv("LSSIM_NO_LORA") ? "none" : "LR2021"; }
/* DIAG's LR2021 temperature and supply: a plausible reading with the LR stand-in. */
bool lr20xx_chip_health(lr20xx_health_t *out)
{
    if (!getenv("LSSIM_LRIQ") || !out) return false;
    out->temp_c10 = 327; out->vbat_mv = 3328; out->age_s = 7; out->read_us = 3700;
    return true;
}
bool ls_lora_fsk_active(void) { return false; }
#include "lssim_exp_air.h"     /* LSSIM_AIR: something for the experiments to hear */
static bool s_scanning;
bool ls_lora_scanning(void) { return s_scanning; }
/* LSSIM_LR_FALLS: a made-up band in front of the LR2021 (lr_air.h), swept
   and transformed with the driver's own arithmetic. */
#include "lr_air.h"
#include "lr_fine.h"
#include "esp_timer.h"
static lra_t s_lra = { .tx = LRA_WORLD, .n = LRA_WORLD_N, .own_marks = true, .seed = 7 };
extern int lssim_tones(double hz[8]);
/* LSSIM_WF_TONE: those carriers and nothing else in front of the chip. */
static void lra_tones(void)
{
    static lra_tx_t cw[8];
    double hz[8];
    const int n = lssim_tones(hz);
    if (!n) return;
    for (int i = 0; i < n; i++) cw[i] = (lra_tx_t){ .hz = hz[i], .dbm = -80, .kind = LRA_CW };
    s_lra.tx = cw; s_lra.n = n;
}
static bool lrf_on(void) { return getenv("LSSIM_LR_FALLS") || getenv("LSSIM_LR_CHIP"); }
static uint32_t s_lrf_lo, s_lrf_hi; static bool s_lrf_wide; static int s_lrf_asked, s_lrf_at;
static lr_wide_run_t s_lrf;
static lr_fine_run_t s_lrf_fine;
static bool s_lrf_one;
static bool lrf_plan(uint32_t lo, uint32_t hi, int n)
{
    s_lrf_one = lr_fine_plan(&s_lrf_fine, lo, hi, n);
    if (s_lrf_one) { s_lrf.p = s_lrf_fine.p; lr_fine_start(&s_lrf_fine); }
    return s_lrf_one || lr_wide_plan(&s_lrf.p, lo, hi, n);
}
void lr20xx_scan_wide(int cols) { s_lrf_asked = cols; }
bool lr20xx_scan_fft_ok(void) { return lrf_on() && !getenv("LSSIM_LR_NOFFT"); }
int lr20xx_scan_wide_cols(void) { return s_lrf_wide ? s_lrf.p.cols : 0; }
int lr20xx_scan_wide_points(void) { return lr_wide_points(&s_lrf.p); }
int lr20xx_scan_wide_at(void) { return lr_wide_ready(&s_lrf); }
bool lr20xx_scan_is_wide(void) { return s_lrf_wide; }
uint32_t lr20xx_scan_wide_passes(void) { return s_lrf.passes; }
uint32_t lr20xx_scan_wide_gap_ms(void) { return 12; }
static int lrf_pass(float *d, int n, bool *done)
{
    const double t = esp_timer_get_time() / 1e6;
    *done = false;
    if (!s_lrf_wide) {
        const double each = (double)(s_lrf_hi - s_lrf_lo) / (n - 1);
        const struct { int looks; uint32_t settle_us; } p = { each <= 3076923 ? 1 : (int)ceil(each / 3076923), 300 };
        const struct { double hz; } bw = { each < 200e3 ? 200e3 : each > 3076923 ? 3076923 : each };
        for (int us = 0; us < 20000; us += p.settle_us + 150) {
            const int i = s_lrf_at / p.looks, k = s_lrf_at % p.looks;
            const float v = lra_rssi(&s_lra, t + us / 1e6, s_lrf_lo + (double)(s_lrf_hi - s_lrf_lo) * (2.0 * s_lrf_at - p.looks + 1) / (2.0 * p.looks * (n - 1)), bw.hz);
            if (!k || v > d[i]) d[i] = v;
            if (++s_lrf_at == n * p.looks) { s_lrf_at = 0; *done = true; break; }
        }
        ls_shim_time_advance(20000);
        return n;
    }
    if (n != s_lrf.p.cols) { lrf_plan(s_lrf_lo, s_lrf_hi, n); lr_wide_start(&s_lrf); }
    static int64_t t0;
    if (s_lrf_one) {
        static int8_t iq[2 * LR_FINE_SAMPLES];
        static unsigned shot;
        if (!s_lrf_fine.shots) t0 = esp_timer_get_time();
        lra_shot(&s_lra, t, lr_fine_hz(&s_lrf_fine, shot), s_lrf.p.rate, s_lrf.p.code, iq, LR_FINE_SAMPLES);
        ls_shim_time_advance(6500 + (int)(LR_FINE_SAMPLES * 1e6 / s_lrf.p.rate));
        lr_fine_add(&s_lrf_fine, shot++, iq);
        s_lrf.passes = s_lrf_fine.shots;
        if (s_lrf_fine.shots < 2 || esp_timer_get_time() - t0 < 85000) return n;
        lr_fine_dbm(&s_lrf_fine, -119.7f + 10 * log10f(s_lrf.p.rate / 3330000.0f), d);
        lr_fine_row(&s_lrf_fine);
        *done = true;
        return n;
    }
    for (int us = 0; us < 4000 && !*done; ) {
        const int look = 2200 + (int)(256e6 / s_lrf.p.rate), k = lr_wide_look(&s_lrf);
        if (!s_lrf.at) t0 = esp_timer_get_time();
        uint8_t b[256];
        lra_look(&s_lra, esp_timer_get_time() / 1e6, lr_wide_look_hz(&s_lrf.p, k), s_lrf.p.rate, s_lrf.p.code, b);
        ls_shim_time_advance(look);
        us += look;
        *done = lr_wide_feed(&s_lrf, b, esp_timer_get_time() - t0 >= 85000);
    }
    lr_wide_dbm(&s_lrf, -178.5f, d);
    return n;
}
esp_err_t ls_lora_scan_begin(uint32_t a, uint32_t b)
{ if (lrf_on()) {
    const bool same = a == s_lrf_lo && b == s_lrf_hi && s_scanning;
    s_lrf_lo = a; s_lrf_hi = b; s_scanning = true;
    lra_tones();
    if (same) return 0;
    if (getenv("LSSIM_LR_CHIP")) printf("lssim: LR chip center %u\n", (unsigned)(a + (b - a) / 2));
    /* LSSIM_LR_CHIP_CRC=N: the first N starts fail. */
    static int failed;
    if (getenv("LSSIM_LR_CHIP_CRC") && failed < atoi(getenv("LSSIM_LR_CHIP_CRC"))) { failed++; s_scanning = false; return -1; }
    s_lrf_at = 0;
    s_lrf_wide = s_lrf_asked && a >= 104000000 && lr20xx_scan_fft_ok() && lrf_plan(a, b, s_lrf_asked);
    lr_wide_start(&s_lrf); return 0; }
  if (!air_on()) return -1; air_scan_begin(a, b); s_scanning = true; return 0; }
int ls_lora_scan_sweep(float *d, int n) { return s_scanning ? air_scan(d, n) : 0; }
/* The waterfall sweeps a pass at a time now. Nothing here either. */
int ls_lora_scan_pass(float *d, int n, bool *done)
{ if (lrf_on() && s_scanning) return lrf_pass(d, n, done);
  const int got = s_scanning ? air_scan(d, n) : 0; if (done) *done = got > 0; return got; }
esp_err_t ls_lora_scan_end(void) { s_scanning = false; return 0; }

/* Host inspector uses the production bookkeeping; no RF is involved. */
#include "esp_timer.h"
static ls_inspect_tracker_t s_probe;
static bool s_probe_init;
static void probe_init(void) { if (!s_probe_init) { ls_inspect_init(&s_probe); s_probe_init = true; } }
void ls_mesh_inspect_get(ls_inspect_tracker_t *out)
{
    probe_init(); ls_inspect_tick(&s_probe, (uint32_t)(esp_timer_get_time() / 1000));
    const char *mode = getenv("LSSIM_MESH_INSPECT");
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (mode && !strcmp(mode, "reply") && s_probe.result.state == LS_INSPECT_WAITING &&
        now - s_probe.result.started_ms >= 200) {
        if (s_probe.result.kind == LS_INSPECT_TRACE) {
            const int8_t snrs[] = {-12, 20, 32};
            ls_inspect_trace(&s_probe, now, s_probe.result.tag, 0, s_probe.result.hashes,
                3, snrs, 3, -92, 6.5f);
        } else if (s_probe.result.kind == LS_INSPECT_LOGIN) {
            /* RESP_SERVER_LOGIN_OK as a guest, firmware level 2. */
            uint8_t data[16] = {0};
            data[6] = 0; data[7] = 1; data[12] = 2;
            ls_inspect_telemetry(&s_probe, now, s_probe.result.peer, data, sizeof(data), -92, 6.5f);
        } else if (s_probe.result.kind == LS_INSPECT_STATUS) {
            uint8_t data[28] = {0};
            memcpy(data, &s_probe.result.tag, 4);
            data[4] = 0xA0; data[5] = 0x0F; /* 4000mV */
            data[12] = 12; data[16] = 5; data[20] = 3; data[24] = 123;
            ls_inspect_telemetry(&s_probe, now, s_probe.result.peer, data, sizeof(data), -92, 6.5f);
        } else {
            uint8_t data[] = {0,0,0,0, 1,116,1,144, 1,103,0,225, 2,104,100};
            memcpy(data, &s_probe.result.tag, 4);
            ls_inspect_telemetry(&s_probe, now, s_probe.result.peer, data, sizeof(data), -92, 6.5f);
        }
    }
    if (out) *out = s_probe;
}
void ls_mesh_inspect_set_options(ls_inspect_options_t o) { probe_init(); ls_inspect_options(&s_probe, o); }
static const char *kind_word(ls_inspect_kind_t kind)
{
    return kind == LS_INSPECT_TRACE ? "trace" : kind == LS_INSPECT_STATUS ? "status" :
        kind == LS_INSPECT_LOGIN ? "login" : "telemetry";
}
static ls_inspect_state_t stub_request(const char *id, ls_inspect_kind_t kind, const char *pw)
{
    probe_init();
    bool login_role = false;
    for (int i = 0; i < N_PEERS; i++)
        if (!strcmp(PEERS[i].id, id))
            login_role = PEERS[i].type == LS_MESH_ROLE_REPEATER || PEERS[i].type == LS_MESH_ROLE_ROOM;
    if (ls_inspect_needs_login(&s_probe, id, kind, login_role)) {
        fprintf(stderr, "mesh-stub inspect %s %s %d\n", kind_word(kind), id, LS_INSPECT_NEEDS_LOGIN);
        return LS_INSPECT_NEEDS_LOGIN;
    }
    ls_inspect_state_t state = ls_inspect_begin(&s_probe, (uint32_t)(esp_timer_get_time() / 1000),
        s_probe.result.tag + 1, id, kind, s_stats.tx_enabled);
    if (kind == LS_INSPECT_LOGIN) fprintf(stderr, "mesh-stub login password '%s'\n", pw ? pw : "");
    if (state == LS_INSPECT_WAITING && kind == LS_INSPECT_TRACE) {
        s_probe.result.hash_size = 1; s_probe.result.hop_count = 3;
        memcpy(s_probe.result.hashes, "ABC", 3);
    }
    fprintf(stderr, "mesh-stub inspect %s %s %d\n", kind_word(kind), id, state);
    return state;
}
ls_inspect_state_t ls_mesh_inspect_request(const char *id, ls_inspect_kind_t kind,
    const uint8_t *route, uint8_t count, uint8_t width)
{
    (void)route; (void)count; (void)width;
    return stub_request(id, kind, "");
}
ls_inspect_state_t ls_mesh_inspect_login(const char *id, const char *password)
{
    return stub_request(id, LS_INSPECT_LOGIN, password);
}
static ls_inspect_allow_t s_allow;
bool ls_mesh_telem_allowed(const char *id) { return ls_inspect_allowed(&s_allow, id); }
int ls_mesh_telem_allow_count(void) { return ls_inspect_allow_count(&s_allow); }
esp_err_t ls_mesh_telem_allow(const char *id, bool allow)
{
    bool ok = ls_inspect_allow_set(&s_allow, id, allow);
    fprintf(stderr, "mesh-stub telem-allow %s %d\n", id, allow);
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

int ls_mesh_forget_peer(const char *id)
{
    fprintf(stderr, "mesh-stub forget %s\n", id ? id : "all");
    return ls_mesh_peer_known(id) ? 1 : 0;
}
esp_err_t ls_mesh_radio_default(void)
{
    s_radio.freq_hz = 910525000u; s_radio.sf = 7;
    s_radio.bw_hz = 62500; s_radio.power_dbm = 22;
    fprintf(stderr, "mesh-stub radio default\n"); return ESP_OK;
}
