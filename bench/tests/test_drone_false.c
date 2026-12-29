/* How often DRONES cries wolf, and whether it still finds a drone.

   The production worker, the production LR2021 survey and the production
   rules run on a clock this file owns, against a made-up air
   (fixtures/drone_air.h). Each scene runs on both radios: the SX1262 and the
   LR2021 with its own programs. False scenes have no drone in them, so every
   entry is a false alarm. Found scenes have one drone link and a quiet or a
   busy neighbourhood round it.

   THE AIR IS MADE UP. The table tells which rule breaks and by what. It is no
   rate for a real street. Two facts of the hardware are not measured either
   and run as a range: how long one step of a level sweep takes, and how often
   the LoRa detector answers to a wide signal that is no LoRa.

   Without anything set this file checks the air itself and what holds today.
   DRONE_FALSE_TABLE=1 prints the tables (a minute), DRONE_FALSE_MIN=60 makes
   their scenes longer, DRONE_FALSE_ONLY=text runs one scene. */
#include "ls_test.h"
#include "../../components/apps/tui/ls_drone_watch.c"
#include "../../components/apps/tui/ls_drone_wide.c"
#include "board/ls_lora_lr20xx.h"
#include "../fixtures/drone_air.h"
#include "esp_heap_caps.h"
#include <stdatomic.h>
#include <stdlib.h>

/* ---- what the rest of the firmware answers ------------------------------ */
static uint32_t pref = SETTINGS_DRONE_WATCH_DEFAULT | 3u;
static bool lease, lr2021;
uint32_t settings_get_drone_watch(void) { return pref; }
bool settings_set_drone_watch(uint32_t p) { pref = p; return true; }
bool ls_mesh_running(void) { return false; }
bool ls_mesh_radio_wanted(void) { return false; }
bool ls_mesh_radio_bg(void) { return false; }
bool ls_mesh_radio_hold(bool on) { (void)on; return true; }
/* MeshCore lets go `mesh_us` after it was asked. */
static int64_t mesh_us, asked;
bool ls_mesh_radio_hold_bg(bool on)
{
    if (!on) { lease = false; asked = 0; return true; }
    if (!asked) asked = esp_timer_get_time() + 1;
    return lease = esp_timer_get_time() + 1 - asked >= mesh_us;
}
bool ls_lora_present(void) { return true; }
void ls_sweep_reader_step(void) {}
ls_lora_chip_t ls_lora_chip(void) { return lr2021 ? LS_LORA_CHIP_LR20XX : LS_LORA_CHIP_SX126X; }
uint32_t ls_lora_caps(void)
{
    const uint32_t both = LS_LORA_CAP_LORA | LS_LORA_CAP_RSSI_INST | LS_LORA_CAP_FSK;
    return lr2021 ? both | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5 | LS_LORA_CAP_CHIP_PROGRAMS : both;
}
void ls_seen_drone(unsigned b, unsigned c, unsigned r, int dbm, unsigned h, int64_t us) { (void)b; (void)c; (void)r; (void)dbm; (void)h; (void)us; }
void ls_seen_observe(const uint8_t a[6], uint8_t t, uint8_t s, uint8_t c, int r, bool v, bool f, uint8_t sec, int64_t us)
{ (void)a; (void)t; (void)s; (void)c; (void)r; (void)v; (void)f; (void)sec; (void)us; }
static unsigned alerts;
bool ls_seen_drone_watch(uint64_t id, int rssi, bool cal, unsigned band, bool nearer, int64_t us)
{ (void)id; (void)rssi; (void)cal; (void)band; (void)nearer; (void)us; alerts++; return true; }
ls_radio_err_t ls_radio_acquire(const char *o, const ls_radio_requirements_t *r, ls_radio_session_t **s) { (void)o; (void)r; (void)s; return LS_RADIO_ERR_UNAVAILABLE; }
ls_radio_err_t ls_radio_iq_configure(ls_radio_session_t *s, const ls_radio_iq_config_t *r, ls_radio_iq_config_t *a) { (void)s; (void)r; (void)a; return LS_RADIO_ERR_UNAVAILABLE; }
ls_radio_err_t ls_radio_iq_set_gain(ls_radio_session_t *s, ls_radio_gain_mode_t mode, int db, int *actual)
{
    (void)s; (void)mode; (void)db; (void)actual; return LS_RADIO_ERR_UNAVAILABLE;
}
ls_radio_err_t ls_radio_iq_start(ls_radio_session_t *s) { (void)s; return LS_RADIO_ERR_UNAVAILABLE; }
ls_radio_err_t ls_radio_iq_stop(ls_radio_session_t *s) { (void)s; return LS_RADIO_OK; }
void ls_radio_release(ls_radio_session_t *s) { (void)s; }
const char *ls_radio_err_name(ls_radio_err_t e) { (void)e; return "no HackRF"; }
ls_radio_err_t ls_radio_iq_retune(ls_radio_session_t *s, uint64_t hz, bool f, uint64_t *a) { (void)s; (void)hz; (void)f; (void)a; return LS_RADIO_ERR_UNAVAILABLE; }
ls_radio_err_t ls_radio_iq_read(ls_radio_session_t *s, void *d, size_t n, uint32_t t, size_t *g) { (void)s; (void)d; (void)n; (void)t; *g = 0; return LS_RADIO_ERR_UNAVAILABLE; }

/* ---- the radio, on the made-up air --------------------------------------- */
static air_t air;
static int64_t step_us;             /* one step of a level sweep: 300 us of settling and the commands */
static float mistaken;              /* share of wide bursts over the channel that the LoRa detector answers to */
static ls_lora_cfg_t radio = { .freq_hz = 910525000, .sf = 7, .bw_hz = 62500 };
static bool receiving;
static int64_t looked;              /* activity: asked up to here */
static uint32_t scan_lo, scan_hi;
static int scan_at;

/* What each source really gets: time with the receiver open on its band, and how much of it the page called running. */
static int64_t open_us[LS_DW_SOURCES], told_us[LS_DW_SOURCES];
static void hear(int64_t us) { if (turn < LS_DW_SOURCES) { open_us[turn] += us; if (view.running[turn]) told_us[turn] += us; } }
static void listen(int64_t us) { hear(us); ls_shim_time_advance(us); }

const ls_lora_cfg_t *ls_lora_cfg(void) { return &radio; }
void ls_lora_cfg_default(ls_lora_cfg_t *c) { *c = (ls_lora_cfg_t){ .freq_hz = 910525000, .sf = 7, .bw_hz = 62500 }; }
bool ls_lora_is_receiving(void) { return receiving; }
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c) { radio = *c; receiving = false; ls_shim_time_advance(1500); return ESP_OK; }
esp_err_t ls_lora_receive(void) { receiving = true; looked = esp_timer_get_time(); return ESP_OK; }
int ls_lora_activity(float *dbm)
{
    const int64_t now = esp_timer_get_time();
    unsigned wide = 0;
    float level = -160, wide_dbm = -160;
    bool heard = air_lora(&air, looked, now, (float)(radio.freq_hz / 1e6), (float)(radio.bw_hz / 1e3), radio.sf, &level, &wide, &wide_dbm);
    hear(now - looked);
    looked = now;
    while (!heard && wide--) if (air_u(&air.rng) < mistaken) { heard = true; level = wide_dbm; }
    *dbm = level;
    return heard ? LS_LORA_PREAMBLE : 0;
}
esp_err_t ls_lora_scan_begin(uint32_t lo, uint32_t hi) { scan_lo = lo; scan_hi = hi; scan_at = 0; ls_shim_time_advance(2000); return ESP_OK; }
esp_err_t ls_lora_scan_end(void) { return ESP_OK; }
int ls_lora_scan_pass(float *row, int n, bool *done)
{
    const int64_t from = esp_timer_get_time();
    *done = false;
    while (scan_at < n) {
        listen(step_us);
        row[scan_at] = air_level(&air, esp_timer_get_time(), (float)((scan_lo + (double)(scan_hi - scan_lo) * scan_at / (n - 1)) / 1e6), 1.0f);
        scan_at++;
        if (esp_timer_get_time() - from >= 20000) break;
    }
    if (scan_at == n) { scan_at = 0; *done = true; }
    return n;
}

/* The survey as the firmware has it, over the few chip calls it makes. */
static atomic_bool s_iq_live_active;
static bool s_bound = true;
static struct { bool lr2021; unsigned fw_major, fw_minor; } s_info = { true, 1, 24 };
static struct { bool rx_mode, rearm, programmed; } lr;
static uint32_t chip_hz;
bool ls_lora_hw_lock_wait(void) { return true; }
bool ls_lora_hw_lock_live(void) { return true; }
void ls_lora_hw_unlock(void) {}
typedef bool (*cop_sweep_sink_t)(void *ctx, int64_t midpoint_us);
static esp_err_t cop_sweep(const lr20xx_chip_sweep_cfg_t *c, float *d, lr20xx_chip_result_t *o, cop_sweep_sink_t s, void *x)
{ (void)c; (void)d; (void)o; (void)s; (void)x; return ESP_FAIL; }
static esp_err_t cop_state_ok_locked(void) { return ESP_OK; }
static esp_err_t cop_finish_locked(bool rx, const char *why) { (void)rx; (void)why; return ESP_OK; }
static esp_err_t setup_radio(unsigned type, uint32_t hz) { (void)type; chip_hz = hz; ls_shim_time_advance(1500); return ESP_OK; }
static esp_err_t step_lr(esp_err_t e, const char *what) { (void)what; return e; }
#define lr20xx_gfsk_set_modulation(rate, shape, bw, dev) ((void)(bw), ESP_OK)
#define lr20xx_fsk_rx_bw(hz) ((lr20xx_rx_bw_t){ (hz), 0 })
#define lr20xx_set_rx(t) ESP_OK
#define lr20xx_set_rf_frequency(hz) (chip_hz = (hz), ls_shim_time_advance(80), ESP_OK)
#define esp_rom_delay_us(us) ls_shim_time_advance(us)
#ifndef LR20XX_PKT_TYPE_GFSK
#define LR20XX_PKT_TYPE_GFSK 0
#endif
static esp_err_t get_rssi_inst_locked(float *dbm)
{
    listen(60);
    *dbm = air_level(&air, esp_timer_get_time(), (float)(chip_hz / 1e6), .5f);
    return ESP_OK;
}
static bool probe_number(const char *s, uint32_t limit, uint32_t *out) { (void)s; (void)limit; (void)out; return false; }
/* One look at each channel in turn, a symbol and the commands each, up to the first that answers. */
esp_err_t lr20xx_chip_cad_scan(const lr20xx_chip_scan_cfg_t *c, lr20xx_cad_sink_t sink, void *ctx, lr20xx_chip_result_t *out)
{
    (void)out;
    int64_t from = esp_timer_get_time();
    for (;;) {
        unsigned tried = 0;
        int hit = -1;
        while (tried < c->n && hit < 0) {
            const lr20xx_chip_chan_t *ch = &c->chans[tried];
            listen((int64_t)air_lora_us(ch->sf, ch->bw_hz / 1000.0f, 1) + 200);
            const int64_t now = esp_timer_get_time();
            unsigned wide = 0;
            float level = -160, wide_dbm = -160;
            bool heard = air_lora(&air, from, now, (float)(ch->hz / 1e6), ch->bw_hz / 1000.0f, ch->sf, &level, &wide, &wide_dbm);
            while (!heard && wide--) heard = wide_dbm > -100 && air_u(&air.rng) < mistaken;
            from = now;
            if (heard) hit = (int)tried;
            tried++;
        }
        if (!sink(ctx, tried, hit, esp_timer_get_time())) return ESP_OK;
    }
}
#define vTaskDelay(t) ls_shim_time_advance((int64_t)(t) * 1000)
#include "../../components/lakeshark/board/lr2021_survey.inc"
#undef vTaskDelay

/* ---- scenes --------------------------------------------------------------- */
typedef struct { const char *name; void (*make)(air_t *a); unsigned source; bool lr_only; } scene_t;
#define ANY LS_DW_SOURCES

static void s_quiet(air_t *a) { (void)a; }
static void routers(air_t *a, unsigned n, const float *mhz, float load, float near_dbm)
{
    for (unsigned i = 0; i < n; i++) {
        const float level = near_dbm - 6.0f * (float)i;
        air_add(a, AIR_BEACON, mhz[i], 18, level, 0);
        air_add(a, AIR_WIFI, mhz[i], 18, level, load);
    }
}
static const float CH_1_6_11[] = { 2412, 2437, 2462, 2412, 2437, 2462 };
static const float CH_ODD[] = { 2422, 2447, 2427, 2452, 2467, 2472 };
static void s_wifi_light(air_t *a) { routers(a, 6, CH_1_6_11, .1f, -45); }
static void s_wifi_busy(air_t *a) { routers(a, 6, CH_1_6_11, .6f, -45); }
static void s_wifi_stream(air_t *a) { routers(a, 3, CH_1_6_11, .95f, -40); }
static void s_wifi_odd(air_t *a) { routers(a, 6, CH_ODD, .6f, -45); }
static void s_wifi_odd_stream(air_t *a) { routers(a, 2, CH_ODD, .95f, -40); }
static void s_bluetooth(air_t *a)
{
    for (unsigned i = 0; i < 3; i++) air_add(a, AIR_BT, 2440, 1, -50 - 8.0f * (float)i, 0);
    for (unsigned i = 0; i < 25; i++) air_add(a, AIR_BLE_ADV, 2402, 2, air_in(&a->rng, -90, -50), air_in(&a->rng, 100, 1000));
}
static void s_oven(air_t *a) { air_add(a, AIR_OVEN, 2446, 1, -40, 18); }
static void s_flat(air_t *a)
{
    s_wifi_busy(a); routers(a, 2, CH_ODD, .3f, -55); s_bluetooth(a); s_oven(a);
    for (unsigned i = 0; i < 4; i++) air_add(a, AIR_ZIGBEE, 2405 + 5.0f * (float)(i * 4 + 1), 2, -65, 300);
}
static void s_own_mesh(air_t *a)
{
    air_add_lora(a, AIR_LORA_FIXED, 910.525f, -45, 4, 7, 62.5f, 0);
    air_add_lora(a, AIR_LORA_FIXED, 906.875f, -55, 6, 11, 250, 0);
}
static void s_fast_mesh(air_t *a) { air_add_lora(a, AIR_LORA_FIXED, 910.3f, -40, .5f, 7, 500, 0); }
static void s_lorawan(air_t *a)
{
    air_add_lora(a, AIR_LORAWAN_UP, 903.9f, -60, .7f, 7, 125, 0);
    for (unsigned i = 0; i < 2; i++) air_add_lora(a, AIR_LORAWAN_DOWN, 923.3f, -70, 1.5f, 7, 500, 0);
}
static void s_meters_few(air_t *a) { for (unsigned i = 0; i < 12; i++) air_add(a, AIR_METER, 915, .1f, air_in(&a->rng, -95, -55), 30); }
static void s_meters_many(air_t *a) { for (unsigned i = 0; i < 150; i++) air_add(a, AIR_METER, 915, .1f, air_in(&a->rng, -100, -50), 30); }
static void s_grid(air_t *a) { for (unsigned i = 0; i < 4; i++) air_add(a, AIR_GRID, 915, .3f, -60 - 8.0f * (float)i, 1.2f); }
static void s_town900(air_t *a) { s_own_mesh(a); s_lorawan(a); s_meters_many(a); s_grid(a); }

/* Drones. The link is there from the start, or comes after 40 s as `later`. */
static void later(air_tx_t *e) { e->from0 = 40000000; }
static void elrs900(air_t *a, float dbm, unsigned sf, unsigned rate) { later(air_add_lora(a, AIR_ELRS900, 915, dbm, 0, sf, 500, rate)); }
static void d_elrs900(air_t *a) { elrs900(a, -70, 7, 100); }
static void d_elrs900_town(air_t *a) { s_town900(a); elrs900(a, -70, 7, 100); }
static void d_elrs900_far(air_t *a) { elrs900(a, -95, 9, 25); }
static void link24(air_t *a, unsigned sf, unsigned rate) { later(air_add_lora(a, AIR_ELRS24, 2440, -70, 0, sf, 812.5f, rate)); }
static void d_elrs24(air_t *a) { link24(a, 6, 250); }
static void d_elrs24_500(air_t *a) { link24(a, 5, 500); }
static void d_elrs24_50(air_t *a) { link24(a, 8, 50); }
static void d_elrs24_weak(air_t *a) { later(air_add_lora(a, AIR_ELRS24, 2440, -95, 0, 6, 812.5f, 250)); }
static void d_elrs24_flat(air_t *a) { s_flat(a); d_elrs24(a); }
static void d_crsf(air_t *a) { air_tx_t *e = air_add(a, AIR_CRSF, 915, .2f, -65, 0); e->rate = 150; later(e); }
static void d_crsf_town(air_t *a) { s_town900(a); d_crsf(a); }
/* Turns of 131 ms (what the usual open-source telemetry radio takes when it is not told otherwise) and of 33 ms. The ground's side says little. */
static void telem(air_t *a, unsigned rate, float dbm)
{
    air_tx_t *e = air_add(a, AIR_TELEM, 915, .1f, dbm, .7f); e->rate = rate; later(e);
    e = air_add(a, AIR_TELEM, 915, .1f, dbm - 25, .08f); e->rate = rate; later(e);
}
static void d_tel(air_t *a) { telem(a, 38, -65); }
static void d_tel_fast(air_t *a) { telem(a, 150, -65); }
static void d_tel_far(air_t *a) { telem(a, 38, -88); }
static void d_tel_town(air_t *a) { s_town900(a); telem(a, 38, -65); }
static void d_tel_fast_town(air_t *a) { s_town900(a); telem(a, 150, -65); }
static float video_dbm = -55;
static void video(air_t *a, float mhz, float bw, float load, bool start) { air_tx_t *e = air_add(a, AIR_OFDM, mhz, bw, video_dbm, load); if (!start) later(e); }
/* 600 tones 15 kHz apart fill 9 of the 10 MHz, 1200 fill 18 of the 20. */
static void d_video_10(air_t *a) { video(a, 2459.5f, 9, .8f, false); }
static void d_video_half(air_t *a) { video(a, 2459.5f, 9, .5f, false); }
static void d_video_20(air_t *a) { video(a, 2444.5f, 18, .8f, false); }
static void d_video_full(air_t *a) { video(a, 2444.5f, 18, 1, false); }
static void d_video_before(air_t *a) { video(a, 2459.5f, 9, 1, true); }
static void d_video_on(air_t *a) { video(a, 2437, 18, .8f, false); }
static void d_video_light(air_t *a) { s_wifi_light(a); video(a, 2459.5f, 9, .8f, false); }
static void d_video_flat(air_t *a) { s_flat(a); video(a, 2459.5f, 9, .8f, false); }

static const scene_t FALSE_[] = {
    { "nothing on the air", s_quiet, ANY, false },
    { "Wi-Fi 1/6/11, light", s_wifi_light, ANY, true },
    { "Wi-Fi 1/6/11, busy", s_wifi_busy, ANY, true },
    { "Wi-Fi 1/6/11, streams", s_wifi_stream, ANY, true },
    { "Wi-Fi 3/8/4/9/12/13, busy", s_wifi_odd, ANY, true },
    { "Wi-Fi 3 and 8, streams", s_wifi_odd_stream, ANY, true },
    { "Bluetooth, 3 speakers, 25 tags", s_bluetooth, ANY, true },
    { "microwave oven", s_oven, ANY, true },
    { "block of flats 2.4 GHz", s_flat, ANY, true },
    { "own mesh and a neighbour's", s_own_mesh, ANY, false },
    { "mesh at SF7, 500 kHz", s_fast_mesh, ANY, false },
    { "LoRaWAN with gateways", s_lorawan, ANY, false },
    { "12 smart meters", s_meters_few, ANY, false },
    { "150 smart meters", s_meters_many, ANY, false },
    { "power company's mesh", s_grid, ANY, false },
    { "town, all of 900 MHz", s_town900, ANY, false },
};
static const scene_t FOUND[] = {
    { "ELRS 900, 100 Hz, -70 dBm", d_elrs900, LS_DW_ELRS900, false },
    { "same in the town", d_elrs900_town, LS_DW_ELRS900, false },
    { "ELRS 900, 25 Hz, -95 dBm", d_elrs900_far, LS_DW_ELRS900, false },
    { "Crossfire timing, 150 Hz", d_crsf, LS_DW_ELRS900, true },
    { "same in the town", d_crsf_town, LS_DW_ELRS900, true },
    { "telemetry, turns of 131 ms", d_tel, LS_DW_HOPPER900, false },
    { "same in the town", d_tel_town, LS_DW_HOPPER900, false },
    { "telemetry, turns of 33 ms", d_tel_fast, LS_DW_HOPPER900, false },
    { "same in the town", d_tel_fast_town, LS_DW_HOPPER900, false },
    { "telemetry, far", d_tel_far, LS_DW_HOPPER900, false },
    { "ELRS 2.4, 250 Hz, -70 dBm", d_elrs24, LS_DW_ELRS24, true },
    { "ELRS 2.4, 500 Hz", d_elrs24_500, LS_DW_ELRS24, true },
    { "ELRS 2.4, 50 Hz", d_elrs24_50, LS_DW_ELRS24, true },
    { "ELRS 2.4, 250 Hz, -95 dBm", d_elrs24_weak, LS_DW_ELRS24, true },
    { "250 Hz in the block of flats", d_elrs24_flat, LS_DW_ELRS24, true },
    { "video 10 MHz at 2459.5", d_video_10, LS_DW_WIDE24, true },
    { "same, on the air half the time", d_video_half, LS_DW_WIDE24, true },
    { "same, always, before DRONES", d_video_before, LS_DW_WIDE24, true },
    { "same, Wi-Fi 1/6/11 light", d_video_light, LS_DW_WIDE24, true },
    { "same in the block of flats", d_video_flat, LS_DW_WIDE24, true },
    { "video 20 MHz at 2444.5", d_video_20, LS_DW_WIDE24, true },
    { "same, never off the air", d_video_full, LS_DW_WIDE24, true },
    { "video 20 MHz on channel 6", d_video_on, LS_DW_WIDE24, true },
};
enum { NFALSE = sizeof(FALSE_) / sizeof(FALSE_[0]), NFOUND = sizeof(FOUND) / sizeof(FOUND[0]) };

typedef struct {
    float hours, alerts;                        /* alerts: notices to the user */
    float standing[LS_DW_SOURCES][3];           /* seconds with an entry SEEN, POSSIBLE, LIKELY or better */
    unsigned runs, found, before, seen, seen_before; /* runs that count the wanted source after the drone came, and before it; that show it at all */
    float after, seen_after;
} tally_t;

static uint32_t only;       /* these sources and no others */

static void reset(void)
{
    ls_shim_time_set(1000000);
    release(); ls_dronelink_tick(false, 0); ls_rid_clear();
    memset(&wide, 0, sizeof(wide)); memset(s_wide, 0, sizeof(s_wide)); memset(&s_past, 0, sizeof(s_past)); wide_round = s_round = 0; wide_us = 0;
    memset(tracks, 0, sizeof(tracks)); memset(evidence, 0, sizeof(evidence)); memset(&view, 0, sizeof(view));
    memset(&hops, 0, sizeof(hops)); elrs_channel = elrs_sf = 0; elrs_level = 0;
    memset(&elrs,0,sizeof(elrs));memset(&burst24,0,sizeof(burst24));
    memset(&link_evidence, 0, sizeof(link_evidence));
    link_cursor = (lr_link_cursor_t){0}; link_retry_us = 0;
    turn = LS_DW_SOURCES; turn_at = cycle_at = rid_at = elrs_hop_at = legacy_poll_at = 0;
    fpv_channel = 0; fallback = false; alerts = 0;
    radio = (ls_lora_cfg_t){ .freq_hz = 910525000, .sf = 7, .bw_hz = 62500 };
    pref = only ? only : SETTINGS_DRONE_WATCH_DEFAULT | 3u;
    ls_drone_watch_foreground(true);
    char text[4096];
    FILE *f = fopen(DRONE_DEFAULTS, "rb");
    LS_CHECK(f);
    if (!f) return;
    const size_t n = fread(text, 1, sizeof(text), f);
    fclose(f);
    LS_CHECK(ls_drone_watch_configure(text, n));
}

static void run(const scene_t *s, bool chip, float minutes, unsigned seed, tally_t *t)
{
    lr2021 = chip;
    reset();
    air_begin(&air, seed);
    s->make(&air);
    /* A round of all the sources takes minutes, and a link comes at any point of it. */
    const int64_t t0 = esp_timer_get_time(), more = (int64_t)(seed - 1) * 17000000 % 190000000;
    int64_t comes = 0, end = t0 + (int64_t)(minutes * 60e6f);
    for (int i = 0; i < air.n; i++) if (air.tx[i].from0) comes = air.tx[i].from0 += t0 + more;
    if (comes) end += more;
    int64_t sample = t0, drawn = 0, first = 0, seen = 0;
    bool before = false, seen_before = false;
    while (esp_timer_get_time() < end) {
        ls_drone_watch_step(esp_timer_get_time());
        ls_shim_time_advance(5000);
        const int64_t now = esp_timer_get_time();
        if (now - drawn < 100000) continue;
        drawn = now;                                /* the page draws, and says what the wide source swept */
        ls_drone_watch_entry_t page[LS_DRONE_WIDES];
        const int shapes = ls_drone_wide(page, LS_DRONE_WIDES, now);
        while (sample <= now) {
            sample += 1000000;
            unsigned have[LS_DW_SOURCES][3] = {{0}};
            for (unsigned i = 0; i < LS_DW_ENTRIES + (unsigned)shapes; i++) {
                const ls_drone_watch_entry_t *e = i < LS_DW_ENTRIES ? &tracks[i].pub : &page[i - LS_DW_ENTRIES];
                if (!e->id) continue;
                have[e->source][e->confidence >= LS_DW_LIKELY ? 2 : e->confidence == LS_DW_POSSIBLE] = 1;
                if (e->source != s->source) continue;
                const bool counts = e->confidence > LS_DW_SEEN;
                if (comes && now < comes) { seen_before = true; before |= counts; }
                else if (e->last_us >= comes) { if (!seen) seen = now; if (!first && counts) first = now; }
            }
            for (unsigned k = 0; k < LS_DW_SOURCES; k++)
                for (unsigned c = 0; c < 3; c++) t->standing[k][c] += (float)have[k][c];
        }
    }
    t->hours += minutes / 60;
    t->alerts += (float)alerts;
    t->runs++;
    t->before += before; t->seen_before += seen_before;
    if (seen) { t->seen++; t->seen_after += (float)((seen - (comes ? comes : t0)) / 1e6); }
    if (first) { t->found++; t->after += (float)((first - (comes ? comes : t0)) / 1e6); }
}

/* All on, or one source alone: seconds of each minute it listens, with MeshCore slow to let go of the radio, and all of
   it called running (a sweep says so after its first 20 ms). */
LS_CASE(every_source_listens_its_share_and_says_so)
{
    static const char *const name[] = { "ELRS 900", "ELRS 2.4", "hopper 900", "wide 2.4" };
    for (int alone = -1; alone < 4; alone++) for (mesh_us = 0; mesh_us <= 100000; mesh_us += 50000) {
        tally_t t = {0};
        memset(open_us, 0, sizeof(open_us)); memset(told_us, 0, sizeof(told_us));
        only = alone < 0 ? 0 : 3u | 4u << alone;
        run(&FALSE_[0], true, 4, 1, &t);
        for (int k = 0; k < 4; k++) {
            const float s = (float)open_us[k] / 4e6f;
            if (getenv("DRONE_FALSE_TABLE") && (alone < 0 || alone == k))
                printf("%-10s %-6s MeshCore %3d ms: %5.0f ms a minute, called running %5.0f\n", name[k], alone < 0 ? "all on" : "alone", (int)(mesh_us / 1000), (double)s * 1000, (double)told_us[k] / 4e3);
            if (alone >= 0 && alone != k) { LS_CHECK(!open_us[k]); continue; }
            LS_CHECK_MSG(s > (alone < 0 ? 10 : 40), "%s: %.1f s a minute", name[k], (double)s);
            LS_CHECK_MSG((double)told_us[k] > .98 * (double)open_us[k], "%s: %.1f s of %.1f called running", name[k], (double)told_us[k] / 4e6, (double)s);
        }
    }
    only = 0; mesh_us = 0;
}

static float minutes_each(float normal)
{
    const char *m = getenv("DRONE_FALSE_MIN");
    return m && atof(m) > 0 ? (float)atof(m) : normal;
}
static bool wanted(const char *name) { const char *o = getenv("DRONE_FALSE_ONLY"); return !o || strstr(name, o); }

/* One line: alerts an hour, then the share of the time each source stood
   there with a false entry, POSSIBLE/LIKELY, and the wide one as a SIGNAL. */
static void line(const char *radio_name, const char *name, const tally_t *t)
{
    printf("%-7s %-32s %6.1f ", radio_name, name, t->alerts / t->hours);
    const unsigned show[] = { LS_DW_ELRS900, LS_DW_HOPPER900, LS_DW_ELRS24, LS_DW_WIDE24 };
    for (unsigned i = 0; i < 4; i++) {
        const float all = t->hours * 3600;
        printf(" %4.0f/%-4.0f", 100 * t->standing[show[i]][1] / all, 100 * t->standing[show[i]][2] / all);
    }
    printf(" %4.0f\n", 100 * t->standing[LS_DW_WIDE24][0] / (t->hours * 3600));
}

static bool tables(void) { return getenv("DRONE_FALSE_TABLE") != NULL; }

LS_CASE(false_alarms_by_scene)
{
    if (!tables()) return;
    step_us = 500; mistaken = .02f;
    printf("\nNO DRONE IN THE AIR (made up), sweep step 0.5 ms, 2 %% of wide bursts taken for LoRa\n"
           "%-7s %-32s %6s  %-9s %-9s %-9s %-9s %s\n", "radio", "scene", "alerts", "ELRS 900", "HOP 900", "ELRS 2.4", "WIDE 2.4", "WIDE, a SIGNAL");
    printf("%-7s %-32s %6s  %% of the time POSSIBLE/LIKELY\n", "", "", "/hour");
    for (unsigned chip = 0; chip < 2; chip++)
        for (unsigned i = 0; i < NFALSE; i++) {
            if (!wanted(FALSE_[i].name) || (!chip && FALSE_[i].lr_only)) continue;
            tally_t t = {0};
            for (unsigned seed = 1; seed <= 3; seed++) run(&FALSE_[i], chip, minutes_each(10), seed, &t);
            if (!getenv("DRONE_FALSE_MIN")) LS_CHECK(t.alerts==0);
            line(chip ? "LR2021" : "SX1262", FALSE_[i].name, &t);
        }
}

LS_CASE(drones_found_by_scene)
{
    if (!tables()) return;
    const unsigned found_runs = getenv("DRONE_FALSE_FOUND") ? (unsigned)atoi(getenv("DRONE_FALSE_FOUND")) : 10;
    step_us = 500; mistaken = .02f;
    printf("\nONE DRONE LINK, it comes after 40 s (made up)\n%-7s %-32s %6s %8s %7s  %-9s %8s %7s\n", "radio", "scene", "COUNTS", "after s", "before", "is SHOWN", "after s", "before");
    for (unsigned chip = 0; chip < 2; chip++)
        for (unsigned i = 0; i < NFOUND; i++) {
            if (!wanted(FOUND[i].name) || (!chip && FOUND[i].lr_only)) continue;
            tally_t t = {0};
            for (unsigned seed = 1; seed <= found_runs; seed++) run(&FOUND[i], chip, minutes_each(FOUND[i].source == LS_DW_ELRS24 ? 9 : 4), seed, &t);
            if (FOUND[i].make==d_elrs900_far && found_runs==10 && !getenv("DRONE_FALSE_MIN")) {
                LS_CHECK(t.before==0 && t.found >= (chip ? 8 : 4));
            }
            if (FOUND[i].source==LS_DW_ELRS24 && found_runs==10 && !getenv("DRONE_FALSE_MIN")) {
                LS_CHECK(t.before==0);
                LS_CHECK(t.found >= (FOUND[i].make==d_elrs24_50 ? 7 : FOUND[i].make==d_elrs24_flat ? 8 : 10));
            }
            printf("%-7s %-32s %3u/%-2u %8.0f %4u/%-2u  %3u/%-5u %8.0f %4u/%-2u\n", chip ? "LR2021" : "SX1262", FOUND[i].name, t.found, t.runs, t.found ? t.after / (float)t.found : 0, t.before, t.runs,
                   t.seen, t.runs, t.seen ? t.seen_after / (float)t.seen : 0, t.seen_before, t.runs);
        }
}

/* The two facts nobody has measured, each over the range it could have. */
LS_CASE(what_the_two_unknowns_do)
{
    static const float SHARE[] = { 0, .001f, .005f, .02f };
    static const int64_t STEP[] = { 200, 500, 1000, 2000 };
    static const char *const LORA_IN[] = { "Wi-Fi 1/6/11, light", "Wi-Fi 1/6/11, busy", "block of flats 2.4 GHz" };
    if (!tables() || getenv("DRONE_FALSE_ONLY")) return;
    step_us = 500;
    printf("\nELRS 2.4 with no drone there, by the share of wide bursts the LoRa detector takes for LoRa:\n%% of the time it counts / is only a SIGNAL, then alerts an hour\n%-32s", "");
    for (unsigned k = 0; k < 4; k++) printf("   %6.1f %%   ", 100 * SHARE[k]);
    for (unsigned s = 0; s < 3; s++) {
        printf("\n%-32s", LORA_IN[s]);
        for (unsigned k = 0; k < 4; k++) {
            tally_t t = {0};
            mistaken = SHARE[k];
            for (unsigned i = 0; i < NFALSE; i++)
                for (unsigned seed = 1; seed <= 5; seed++) if (!strcmp(FALSE_[i].name, LORA_IN[s])) run(&FALSE_[i], true, minutes_each(10), seed, &t);
            printf(" %4.0f/%-3.0f %4.0f", 100 * (t.standing[LS_DW_ELRS24][1] + t.standing[LS_DW_ELRS24][2]) / (t.hours * 3600), 100 * t.standing[LS_DW_ELRS24][0] / (t.hours * 3600), t.alerts / t.hours);
        }
    }
    printf("\nfound of 10, 250 Hz link in the flats");
    for (unsigned k = 0; k < 4; k++) {
        tally_t t = {0};
        mistaken = SHARE[k];
        for (unsigned i = 0; i < NFOUND; i++)
            for (unsigned seed = 1; seed <= 10; seed++) if (!strcmp(FOUND[i].name, "250 Hz in the block of flats")) run(&FOUND[i], true, 4, seed, &t);
        printf("  %5u/%-2u", t.found, t.before);
    }
    puts("");
    if (getenv("DRONE_FALSE_LORA")) return;
    mistaken = 0;
    printf("\nWide 2.4 GHz by the time of one step of the sweep: found of 10 / shown before it came, then %% of the time shown with no drone.\nAll of it as a SIGNAL, which is neither a drone nor an alert\n%-32s", "");
    for (unsigned k = 0; k < 4; k++) printf("  %4.1f ms ", (double)STEP[k] / 1000);
    for (unsigned i = 0; i < NFOUND; i++) {
        if (FOUND[i].source != LS_DW_WIDE24) continue;
        printf("\n%-32s", FOUND[i].name);
        for (unsigned k = 0; k < 4; k++) {
            tally_t t = {0};
            step_us = STEP[k];
            for (unsigned seed = 1; seed <= 10; seed++) run(&FOUND[i], true, 3, seed, &t);
            printf("  %5u/%-2u", t.seen, t.seen_before);
        }
    }
    for (unsigned i = 0; i < NFALSE; i++) {
        if (!FALSE_[i].lr_only) continue;
        printf("\n%-32s", FALSE_[i].name);
        for (unsigned k = 0; k < 4; k++) {
            tally_t t = {0};
            step_us = STEP[k];
            for (unsigned seed = 1; seed <= 3; seed++) run(&FALSE_[i], true, minutes_each(10), seed, &t);
            printf("  %5.0f %% ", 100 * t.standing[LS_DW_WIDE24][0] / (t.hours * 3600));
        }
    }
    puts("");
}

/* The made-up air must be what the scenes say. A receiver that waits on one
   channel meets a hopper in its share of the time; a hopper with a fixed step
   once walked along with the scanner and was never met at all. */
LS_CASE(the_air_is_what_the_scenes_say)
{
    static air_t a;
    float level, w;
    unsigned wide, met = 0, met_sf = 0, looks = 0;
    air_begin(&a, 3);
    air_add_lora(&a, AIR_ELRS24, 2440, -70, 0, 6, 812.5f, 250);
    for (unsigned i = 0; i < 4000; i++, looks++) {
        const int64_t t = (int64_t)i * 250000;
        met += air_lora(&a, t, t + 250000, 2400.4f + (float)(i % 80), 812.5f, 6, &level, &wide, &w);
        met_sf += air_lora(&a, t, t + 250000, 2400.4f + (float)(i % 80), 812.5f, 7, &level, &wide, &w);
    }
    /* 16 ms on each of 80 channels, 250 ms of waiting: 266 of 1280. */
    LS_NEAR((float)met / (float)looks, .21f, .03f);
    LS_EQ_UINT(met_sf, 0);

    unsigned on = 0, off = 0;
    air_begin(&a, 4);
    air_add(&a, AIR_WIFI, 2437, 18, -50, .6f);
    for (unsigned i = 0; i < 40000; i++) {
        on += air_level(&a, (int64_t)i * 1700, 2440, 1) > -80;
        off += air_level(&a, (int64_t)i * 1700 + 800, 2448, 1) > -80;
    }
    LS_NEAR((float)on / 40000, .57f, .1f);
    LS_EQ_UINT(off, 0);
}

/* 900 MHz traffic with no drone in it, and the links that are found today. */
LS_CASE(meters_and_meshes_are_no_drones)
{
    step_us = 500; mistaken = .02f;
    for (unsigned chip = 0; chip < 2; chip++)
        for (unsigned i = 0; i < NFALSE; i++) {
            if (FALSE_[i].lr_only) continue;
            tally_t t = {0};
            run(&FALSE_[i], chip, 5, 1, &t);
            LS_CHECK_MSG(t.alerts == 0, "%s: %.0f alerts on radio %u", FALSE_[i].name, (double)t.alerts, chip);
        }
}

/* A board with the old rules, ten minutes in a house with Wi-Fi and no drone about, read once a minute: the place and
   level of the last answer and the answers a second. It alerted 3 s after the start. The list holds no single looks,
   so these are made of it: each minute's 240 looks are answered at its rate. Which spreading factor answers how
   easily is tried three ways: all alike, one twice as often as the rest, and as the same board counted it on
   25 December with today's rules, ten minutes and some 80 answers (SF6 most, SF8 half as often; no alert).
   DRONE_FALSE_RUNS=500: 0, 15 and 0 of 500 runs gave one alert. */
LS_CASE(a_house_with_wifi_read_by_a_board_gives_no_alarm)
{
    static const struct { float mhz, dbm, a_second; } ELRS[] = {
        { 2408.4f, -73, .15f }, { 2407.4f, -67.5f, 5.75f }, { 2461.4f, -63.5f, .13f }, { 2459.4f, -89, .36f }, { 2452.4f, -76.5f, 1.55f },
        { 2402.4f, -79.5f, .22f }, { 2434.4f, -78, 1.37f }, { 2446.4f, -59.5f, 4.54f }, { 2404.4f, -89.5f, .06f }, { 2426.4f, -89.5f, .10f } };
    static const float EASE[3][4] = { { 1, 1, 1, 1 }, { 1, .5f, .5f, .5f }, { 1.07f, 1.19f, 1.04f, .51f } };
    const unsigned runs = getenv("DRONE_FALSE_RUNS") ? (unsigned)atoi(getenv("DRONE_FALSE_RUNS")) : 20;
    unsigned shown = 0, alarmed[3] = {0};
    for (unsigned k = 0; k < 3; k++) for (unsigned seed = 1; seed <= runs; seed++) {
        ls_rng_t rng;
        ls_rng_seed(&rng, seed);
        int64_t us = 1000000;
        reset();
        for (unsigned m = 0; m < 10; m++) for (unsigned i = 0; i < 240; i++) {
            float p = ELRS[m].a_second / 4;
            if (p > .9f) p = .9f;
            const bool heard = air_u(&rng) < p * EASE[k][elrs_sf];
            ls_drone_watch_elrs24(2400400000u + elrs_channel * 1000000u, elrs_sf, heard ? ELRS[m].dbm : 0, us += 250000);
        }
        for (unsigned i = 0; i < LS_DW_ENTRIES; i++) shown += tracks[i].pub.id && tracks[i].pub.source == LS_DW_ELRS24;
        alarmed[k] += alerts != 0;
    }
    if (runs != 20) printf("alerts in %u runs: %u, %u, %u\n", runs, alarmed[0], alarmed[1], alarmed[2]);
    LS_EQ_UINT(shown, 3 * runs);                            /* and it is still there to see */

    LS_EQ_UINT(alarmed[0], 0);
    LS_EQ_UINT(alarmed[1], 0);
    LS_EQ_UINT(alarmed[2], 0);
}
/* Wi-Fi, on the usual channels or beside them, a microwave oven and Bluetooth have no shape that Wi-Fi cannot have. */
LS_CASE(no_wide_shape_without_a_video_link)
{
    const unsigned runs = getenv("DRONE_FALSE_WIDE") ? (unsigned)atoi(getenv("DRONE_FALSE_WIDE")) : 1;
    mistaken = 0;
    for (air_clean = 0; air_clean <= 16; air_clean += 8) for (step_us = 200; step_us <= 2000; step_us *= 10)
        for (unsigned i = 0; i < NFALSE; i++) {
            if (!FALSE_[i].lr_only || !wanted(FALSE_[i].name)) continue;
            tally_t t = {0};
            for (unsigned seed = 1; seed <= runs; seed++) run(&FALSE_[i], true, 5, seed, &t);
            if (getenv("DRONE_FALSE_WIDE") && t.standing[LS_DW_WIDE24][0]) printf("clean %.0f step %d %s: %.0f s\n", (double)air_clean, (int)step_us, FALSE_[i].name, (double)t.standing[LS_DW_WIDE24][0]);
            LS_CHECK_MSG(!t.standing[LS_DW_WIDE24][0] && !t.alerts, "%s: %.0f s shown at %d us a step", FALSE_[i].name, (double)t.standing[LS_DW_WIDE24][0], (int)step_us);
        }
    air_clean = 8;
}
/* A video link of 10 MHz, or of 20 on none of Wi-Fi's channels, is a signal with a shape: shown, no drone and no alert.
   On a Wi-Fi channel, or under the neighbours' Wi-Fi, it has none, and is missed. */
LS_CASE(video_links_have_a_shape)
{
    static const struct { const char *name; unsigned seen; const char *what; } WANT[] = {
        { "video 10 MHz at 2459.5", 5, "10 MHz at 2460" }, { "same, on the air half the time", 5, "10 MHz at 2460" }, { "same, Wi-Fi 1/6/11 light", 4, "10 MHz at 2460" },
        { "video 20 MHz at 2444.5", 5, "19 MHz at 2444" }, { "same, never off the air", 5, "19 MHz at 2444" }, { "video 20 MHz on channel 6", 0, "" },
        { "same in the block of flats", 0, "" } };
    step_us = 500; mistaken = 0;
    if (getenv("DRONE_FALSE_WIDE") && !getenv("DRONE_FALSE_ONLY"))
        for (unsigned i = 0; i < NFOUND; i++) for (air_clean = 0; air_clean <= 16; air_clean += 8) {
            if (FOUND[i].source != LS_DW_WIDE24) continue;
            printf("%-32s clean %2.0f:", FOUND[i].name, (double)air_clean);
            for (video_dbm = -25; video_dbm >= -85; video_dbm -= 10) {
                tally_t t = {0};
                for (unsigned seed = 1; seed <= 10; seed++) run(&FOUND[i], true, 3, seed, &t);
                printf("  %3.0f dBm %2u %s", (double)video_dbm, t.seen, t.seen ? s_wide[0].channel : "-");
            }
            printf("\n");
        }
    air_clean = 8; video_dbm = -55;
    for (unsigned k = 0; k < sizeof(WANT) / sizeof(WANT[0]); k++)
        for (unsigned i = 0; i < NFOUND; i++) {
            if (FOUND[i].source != LS_DW_WIDE24 || strcmp(FOUND[i].name, WANT[k].name)) continue;
            tally_t t = {0};
            for (unsigned seed = 1; seed <= 5; seed++) run(&FOUND[i], true, 3, seed, &t);
            LS_CHECK_MSG(t.seen >= WANT[k].seen && (WANT[k].seen || !t.seen) && !t.seen_before && !t.found && !t.alerts, "%s: seen %u of 5, %u before it came, %u as a drone",
                         WANT[k].name, t.seen, t.seen_before, t.found);
            if (WANT[k].seen) LS_EQ_STR(s_wide[0].channel, WANT[k].what);
        }
}
LS_CASE(links_that_are_found)
{
    /* ELRS 900 has its spreading factor listened for once in two and a half minutes: one visit finds three in four. */
    static const struct { const char *name; unsigned least; float minutes; } WANT[] = {
        { "ELRS 900, 100 Hz, -70 dBm", 4, 8 }, { "Crossfire timing, 150 Hz", 5, 4 }, { "ELRS 2.4, 250 Hz, -70 dBm", 5, 9 },
        { "telemetry, turns of 131 ms", 5, 4 }, { "telemetry, turns of 33 ms", 4, 4 },
    };
    step_us = 500; mistaken = 0;
    for (unsigned k = 0; k < sizeof(WANT) / sizeof(WANT[0]); k++)
        for (unsigned i = 0; i < NFOUND; i++) {
            if (strcmp(FOUND[i].name, WANT[k].name)) continue;
            tally_t t = {0};
            for (unsigned seed = 1; seed <= 5; seed++) run(&FOUND[i], true, WANT[k].minutes, seed, &t);
            LS_CHECK_MSG(t.found >= WANT[k].least && !t.before, "%s: found %u of %u, %u before it came", WANT[k].name, t.found, t.runs, t.before);
        }
}
