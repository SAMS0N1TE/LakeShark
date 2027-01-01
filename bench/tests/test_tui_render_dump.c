/* LS_TEST_SOURCES: the whole TUI stack with only the panel stubbed */

#include "ls_test.h"
#include "ls_tui.h"
#include "../fixtures/gain.h"
#include "ls_tui_inset.h"
#include "ls_tui_screen.h"
#include "ls_tui_chrome.h"
#include "ls_font.h"
#include "ls_panel.h"
#include "ls_mesh.h"
bool ls_mesh_peer_at(int index, ls_mesh_peer_t *out) { (void)index; (void)out; return false; }
bool ls_radios_who(const char *owner, const char **app) { (void)owner; (void)app; return false; }   /* SETTINGS > RADIO */
bool ls_radios_stop(const char *owner, const char **app) { (void)owner; (void)app; return false; }  /* DRONES */
bool ls_scr_files_show_path(const char *path, void (*done)(void)) { (void)path; (void)done; return true; }   /* LOCKER */
#include "ls_theme.h"
#include "p25_state.h"
#include "radio_endpoint.h"
size_t ls_radio_endpoint_count(void) { return 0; }
ls_radio_err_t ls_radio_endpoint_info(size_t index, ls_radio_endpoint_info_t *out) { (void)index; (void)out; return LS_RADIO_ERR_UNAVAILABLE; }
#include "apps/p25/p25_spectrum.h"
#include "apps/rec/rec_state.h"
#include "ls_experiments.h"
#include "experiments/lr433_history.h"
#include "ls_notify.h"
#include "ls_anim.h"
#include "ls_icons.h"
#include "ls_gauge.h"
void ls_shim_gauge(const ls_gauge_t *g);
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#include "ls_lora.h"
#include "ls_wireless.h"
/* An SX1262: the SUB-GHZ sweep list is the 150-960 MHz one. */
void ls_wireless_get(ls_wireless_snapshot_t *out) { memset(out, 0, sizeof(*out)); }
uint32_t ls_lora_caps(void) { return LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_RSSI_INST; }

/* ---------------------------------------------------------- panel stub -- */

#define NATIVE_W 568
#define NATIVE_H 1232
void ls_slide_want(int side) { (void)side; }          /* the slide sheets, not linked here */
static uint16_t g_fb[NATIVE_W * NATIVE_H];

bool ls_panel_fb(ls_panel_fb_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->pixels = g_fb;
    out->width = NATIVE_W;
    out->height = NATIVE_H;
    return true;
}
void ls_panel_fb_present(void) { }
static int g_rows_y0 = -1, g_rows_y1 = -1;
void ls_panel_fb_present_rows(int y0, int y1) { g_rows_y0 = y0; g_rows_y1 = y1; }

/* ---------------------------------------------------------------- fakes -- */

static rec_hub_status_t s_rec = {
    .phase = REC_CAPTURING,
    .freq_hz = 433920000u,
    .edges = 47,
    .mag_now = 900,
    .mag_thresh = 600,
    .bytes_sec = 48000,
    .captures = 3,
    .receiver_streaming = true,
};
static bool s_rec_armed = true;

void rec_get_hub_status(rec_hub_status_t *out) { if (out) *out = s_rec; }
bool rec_get_autosave(void) { return true; }
bool rec_save_busy(void) { return false; }
uint64_t rec_dir_free_bytes(void) { return 1500ull * 1024 * 1024; }
const char *rec_dir(void) { return "/sdcard/rec"; }
bool rec_active(void) { return s_rec_armed; }
void rec_arm(void) { s_rec_armed = true; }
void rec_arm_request(void) { s_rec_armed = true; }
void rec_disarm(void) { s_rec_armed = false; }
void rec_disarm_only(void) { s_rec_armed = false; }

p25_state_t P25;
#include "apps/fm/fm_state.h"
fm_state_t FM;
void lakeshark_fm_set_gain_live(int v) { FM.gain_tenths = v; }
int lakeshark_fm_squelch_get(void) { return FM.squelch_tenths; }
void ls_rf_adjust(char id, int dir) { (void)id; (void)dir; }
void lakeshark_fm_set_gain(int v) { FM.gain_tenths = v; }
void lakeshark_p25_set_gain(int v) { P25.rtl_gain_tenths = v; }
scan_state_t SCAN;
uint32_t s_tune_freq_hz;

void p25_get_receiver_status(ls_iq_control_status_t *o)
{ if (o) memset(o, 0, sizeof(*o)); }
void p25_spectrum_enable(bool on) { (void)on; }
bool p25_spectrum_enabled(void) { return true; }
void p25_spectrum_init(void) { }
void p25_spectrum_invalidate(void) { }
bool p25_spectrum_tap_hz(int x, int w, uint32_t c, uint32_t s, uint32_t lo,
                         uint32_t hi, uint32_t *out)
{ (void)x;(void)w;(void)c;(void)s;(void)lo;(void)hi; if (out) *out = 851000000u; return true; }

static int s_phase;
bool p25_spectrum_read(float *out, int n, uint32_t now, uint32_t age,
                       p25_spectrum_snapshot_t *snap)
{
    (void)now; (void)age;
    if (snap) {
        memset(snap, 0, sizeof(*snap));
        snap->center_hz = 851012500u;
        snap->span_hz = 240000u;
        snap->fft_bins = (uint16_t)n;
    }
    for (int i = 0; i < n; i++) {
        float v = 0.10f + 0.05f * (float)((i * 7 + s_phase) % 5) / 5.0f;
        /* Three carriers, one drifting. */
        int c0 = n / 5, c1 = n / 2 + (s_phase % 7) - 3, c2 = 4 * n / 5;
        int d0 = i - c0, d1 = i - c1, d2 = i - c2;
        if (d0 > -3 && d0 < 3) v += 0.75f - 0.2f * (float)(d0 < 0 ? -d0 : d0);
        if (d1 > -2 && d1 < 2) v += 0.85f - 0.3f * (float)(d1 < 0 ? -d1 : d1);
        if (d2 > -4 && d2 < 4) v += 0.55f - 0.1f * (float)(d2 < 0 ? -d2 : d2);
        out[i] = v > 1.0f ? 1.0f : v;
    }
    s_phase++;
    return true;
}

uint32_t perf_get_crc_good(void)     { return 48213; }
uint32_t perf_get_crc_err(void)      { return 91; }
uint32_t perf_get_msgs_per_sec(void) { return 37; }

bool radio_health_get(const char *id, void *out)
{
    (void)id; (void)out;
    return false;                       /* no dongle attached */
}
const char *radio_health_state_name(int s) { (void)s; return "absent"; }
/* No radio endpoints registered on this bench. */
ls_radio_err_t ls_radio_endpoint_get(const char *id, ls_radio_endpoint_info_t *out)
{
    (void)id; (void)out;
    return LS_RADIO_ERR_UNAVAILABLE;
}

static int s_bright = 60, s_vol = 40, s_dimt = 60, s_boot = 1;
static bool s_autodim = true, s_usb;
int  settings_get_brightness(void) { return s_bright; }
void settings_set_brightness(int v) { s_bright = v; }
bool settings_get_autodim(void) { return s_autodim; }
void settings_set_autodim(bool v) { s_autodim = v; }
int  settings_get_autodim_timeout(void) { return s_dimt; }
void settings_set_autodim_timeout(int v) { s_dimt = v; }
/* SET goes through display_ctl now; on the bench it is the same fake. */
int  display_ctl_get_user(void) { return s_bright; }
void display_ctl_set_user(int v) { s_bright = v; }
void display_ctl_preview_user(int v) { s_bright = v; }
bool display_ctl_autodim_enabled(void) { return s_autodim; }
void display_ctl_set_autodim(bool v) { s_autodim = v; }
int  display_ctl_autodim_timeout(void) { return s_dimt; }
void display_ctl_set_autodim_timeout(int v) { s_dimt = v; }
int  settings_get_volume(void) { return s_vol; }
void settings_set_volume(int v) { s_vol = v; }
int  settings_get_boot_sound(void) { return s_boot; }
void settings_set_boot_sound(int v) { s_boot = v; }
bool app_usb_autoreboot(void) { return s_usb; }
void app_set_usb_autoreboot(bool v) { s_usb = v; }
bool settings_get_usb_autoreboot(void) { return s_usb; }
void settings_set_usb_autoreboot(bool v) { s_usb = v; }
static bool s_update_check = true;
bool settings_get_update_check(void) { return s_update_check; }
void settings_set_update_check(bool v) { s_update_check = v; }
bool settings_get_gps_on(void) { return true; }
bool settings_get_auto_data(void) { return true; }
void settings_set_auto_data(bool v) { (void)v; }
/* Both default on, the way the firmware's do. */
static bool s_alert_ring = true, s_alert_vibe = true;
static bool s_ant_ext;
static bool s_ant_remember;
bool settings_get_antenna_remember(void) { return s_ant_remember; }
void settings_set_antenna_remember(bool v) { s_ant_remember = v; }
bool settings_get_antenna_external(void) { return s_ant_ext; }
void settings_set_antenna_external(bool v) { s_ant_ext = v; }
void settings_set_antenna_mmcx_tx(bool tx) { (void)tx; }
bool settings_get_antenna_mmcx_tx(void) { return false; }
bool settings_get_alert_ring(void) { return s_alert_ring; }
static int s_notify_sound;
static const char *const s_notify_names[] = { "ALERT", "RADIO KEY", "ROGER", "CHIRP", "OFF" };
const char *const *settings_notification_sound_names(int *count, int *current)
{ if (count) *count = 5; if (current) *current = s_notify_sound; return s_notify_names; }
bool settings_cycle_notification_sound(void) { s_notify_sound = (s_notify_sound + 1) % 5; return true; }
bool snd_alert_start(void) { return true; }
void settings_set_alert_ring(bool v) { s_alert_ring = v; }
static bool s_auto_rotate = true;
bool settings_get_auto_rotate(void) { return s_auto_rotate; }

uint32_t settings_get_rec(const char *name, uint32_t deflt);
void settings_set_rec(const char *name, uint32_t value);
static uint32_t s_rec_wd_units = 2;   /* host: only WARDRIVE's units are kept */
uint32_t settings_get_rec(const char *name, uint32_t deflt)
{ return name && !strcmp(name, "wd_units") && s_rec_wd_units != 2 ? s_rec_wd_units : deflt; }
void settings_set_rec(const char *name, uint32_t value) { if (name && !strcmp(name, "wd_units")) s_rec_wd_units = value; }
void settings_set_auto_rotate(bool v) { s_auto_rotate = v; }
bool settings_get_alert_vibe(void) { return s_alert_vibe; }
/* Sub-GHz display preferences. Real state, because the screen reads them
   back to draw the option lists with the current choice marked. */
static int s_sg_style, s_sg_colour;
int  settings_get_subghz_style(void) { return s_sg_style; }
void settings_set_subghz_style(int v) { s_sg_style = v; }
static int s_compass_opt;
int  settings_get_compass_options(void) { return s_compass_opt; }
bool settings_get_last_fix(float *lat, float *lon) { (void)lat; (void)lon; return false; }
bool settings_set_last_fix(float lat, float lon) { (void)lat; (void)lon; return false; }
bool settings_get_df_offset(int s, int m, float *d) { (void)s; (void)m; (void)d; return false; }
esp_err_t ls_board_hw_antenna_external(bool ext) { (void)ext; return ESP_OK; }
esp_err_t ls_board_hw_antenna_confirm_external(void) { return ESP_OK; }
bool ls_board_hw_antenna_tx_allowed(void) { return true; }
esp_err_t ls_board_hw_antenna_tx_begin(void) { return ESP_OK; }
void ls_board_hw_antenna_tx_end(void) { }
static bool s_stub_mmcx_tx;
void ls_board_hw_antenna_set_mmcx_tx(bool tx) { s_stub_mmcx_tx = tx; }
bool ls_board_hw_antenna_mmcx_tx(void) { return s_stub_mmcx_tx; }
bool ls_board_hw_antenna_is_external(void) { return false; }
void settings_set_df_offset(int s, int m, float d) { (void)s; (void)m; (void)d; }
bool settings_get_df_pattern(int s, int8_t p[36], uint16_t *c) { (void)s; (void)p; (void)c; return false; }
void settings_set_df_pattern(int s, const int8_t p[36], uint16_t c) { (void)s; (void)p; (void)c; }
int  settings_get_df_option(int id, int f) { (void)id; return f; }
void settings_set_df_option(int id, int v) { (void)id; (void)v; }
int  settings_get_df_channels(int s, uint32_t *hz, int m) { (void)s; (void)hz; (void)m; return 0; }
void settings_set_df_channels(int s, const uint32_t *hz, int n) { (void)s; (void)hz; (void)n; }
void settings_set_compass_options(int v) { s_compass_opt = v; }
int  settings_get_subghz_colour(void) { return s_sg_colour; }
void settings_set_subghz_colour(int v) { s_sg_colour = v; }
static int s_sg_expert;
int  settings_get_subghz_expert(void) { return s_sg_expert; }
void settings_set_subghz_expert(int v) { s_sg_expert = v; }
bool settings_get_tx_unlocked(void) { return false; }
void settings_set_tx_unlocked(bool on) { (void)on; }
void settings_set_alert_vibe(bool v) { s_alert_vibe = v; }
void settings_set_haptics(bool on) { (void)on; }
int  settings_get_theme(void) { return 0; }
void settings_set_theme(int v) { (void)v; }
/* SET's Daylight row stores as well as applies. */
static bool s_daylight_stored;
bool settings_get_daylight(void) { return s_daylight_stored; }
void settings_set_daylight(bool v) { s_daylight_stored = v; }

/* ------------------------------------------------------------- helpers -- */

/* GPS screen is outside this pane fixture; the simulator links the real screen. */
void ls_scr_journal_rec_view(void) {}
const ls_tui_screen_t ls_scr_journal = { .name = "JOURNAL" };
const ls_tui_screen_t ls_scr_gps = { .name = "GPS" };

extern const ls_tui_screen_t ls_scr_p25, ls_scr_home, ls_scr_diag,
                             ls_scr_settings, ls_scr_rec,
                             ls_scr_fm, ls_scr_adsb;

static void register_once(void)
{
    if (ls_tui_screen_count()) return;
    ls_tui_screen_register(&ls_scr_home);
    ls_tui_screen_register(&ls_scr_p25);
    ls_tui_screen_register(&ls_scr_settings);
    /* DEMO is gone: it drew a synthetic band from a local noise model, and
       the branch that owns the app model replaced it with the shared
       waterfall, which draws whatever receiver is running. REC takes its
       place here because the point of this case is four different layouts
       rendered for real, and REC is a different shape from the other three. */
    ls_tui_screen_register(&ls_scr_rec);
}

/* Draw the router's whole frame - chrome and the active screen - and leave it
   in the grid for ls_tui_dump. */
static void frame(int times)
{
    tui_surface *sf = ls_tui_surface();
    for (int i = 0; i < times; i++) {
        ls_tui_router_draw(sf);
        ls_tui_present();
    }
}

/* Read one row of the grid back as text, so an assertion can say what it saw. */
static void row_text(int row, char *out, size_t len)
{
    tui_surface *sf = ls_tui_surface();
    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    size_t n = 0;
    for (int x = 0; x < cols && n + 1 < len; x++) {
        char c = sf->back[(size_t)row * cols + x].ch;
        out[n++] = (c >= 0x20 && c < 0x7F) ? c : ' ';
    }
    out[n] = 0;
    (void)rows;
}

static bool row_has(int row, const char *needle)
{
    char buf[200];
    row_text(row, buf, sizeof(buf));
    return strstr(buf, needle) != NULL;
}

static bool grid_has(const char *needle);
static bool sensor_hw_ring, sensor_hw_vibe;
static unsigned sensor_hw_calls, sensor_volume_writes;
void ls_notify_alert_hw(bool ring, bool vibe)
{
    sensor_hw_ring = ring; sensor_hw_vibe = vibe; sensor_hw_calls++;
}

static void sensor_pixels(const char *name, bool wide)
{
    char p[sizeof(LS_SENSOR_RENDER_DIR) + 64]; snprintf(p, sizeof(p), LS_SENSOR_RENDER_DIR "/sensors-%s-%s.ppm", name, wide ? "landscape" : "portrait");
    FILE *f = fopen(p, "wb"); LS_CHECK(f != NULL); if (!f) return;
    int w = wide ? NATIVE_H : NATIVE_W, h = wide ? NATIVE_W : NATIVE_H;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        uint16_t c = g_fb[wide ? (NATIVE_H - 1 - x) * NATIVE_W + y : y * NATIVE_W + x];
        unsigned char rgb[3] = { ((c >> 11) & 31) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31 };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

void sensor_fixture_heard(const lr433_msg_t *m);
void sensor_fixture_quiet(void);
LS_CASE(sensor_history_list_detail_options_and_touch_render)
{
    extern const ls_tui_screen_t ls_scr_experiments;
    register_once();
    ls_tui_screen_register(&ls_scr_experiments);
    ls_exp_register_builtin();
    lr433_history_start();
    lr433_msg_t m = { .proto = LR433_P_ACURITE_TOWER, .channel = 1, .battery_ok = 1,
        .humidity = 62, .kpa = NAN, .rain_mm = NAN, .wind_ms = NAN };
    strcpy(m.id, "001"); sensor_fixture_quiet();
    for (int i = 0; i < 48; i++) { m.temp_c = -18 + 0.12f * i + sinf(i * .45f); sensor_fixture_heard(&m); }
    uint8_t order[SH_SENSORS]; const int kept = lr433_history_list(order);
    static sh_sensor_t one;
    int slot = -1;
    for (int i = 0; i < kept; i++) if (lr433_history_copy(order[i], &one) && !strcmp(one.id, "001")) slot = order[i];
    LS_CHECK(slot >= 0);
    lr433_history_options(slot); lr433_history_name("FREEZER");
    for (int wide = 0; wide < 2; wide++) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_experiments));
        ls_scr_experiments.key(LS_TK_ENTER, 0); frame(2);
        LS_CHECK(grid_has("HEARD NEARBY")); LS_CHECK(grid_has("001")); sensor_pixels("list", wide);
        ls_scr_experiments.key(LS_TK_CHAR, 'e'); frame(3);
        LS_CHECK(grid_has("FREEZER")); LS_CHECK(grid_has("WHAT IT HAS SAID"));
        LS_CHECK(grid_has("LOW")); LS_CHECK(grid_has("MOVED")); sensor_pixels("graph", wide);
        ls_scr_experiments.key(LS_TK_CHAR, 'o'); frame(2);
        LS_CHECK(grid_has("NAME")); LS_CHECK(grid_has("THRESHOLD")); sensor_pixels("options", wide);
        LS_CHECK(!grid_has("RTL-SDR"));
        ls_opt_close();
        ls_scr_experiments.key(LS_TK_ESC, 0); frame(2);
        LS_CHECK(!grid_has("WHAT IT HAS SAID"));
        /* The row chosen by the keyboard opens through its real touch hit. */
        int cols, rows; ls_tui_geometry(&cols, &rows, NULL, NULL);
        for (int y = 0; y < rows; y++) if (row_has(y, "001 ch 1")) {
            char text[200]; row_text(y, text, sizeof(text));      /* sideways the list is one column of two */
            ls_scr_experiments.touch((int)(strstr(text, "001 ch 1") - text), y); frame(2); break;
        }
        LS_CHECK(grid_has("WHAT IT HAS SAID"));
        ls_scr_experiments.key(LS_TK_ESC, 0);
        ls_scr_experiments.key(LS_TK_ESC, 0);
        ls_tui_end();
    }
}

LS_CASE(sensor_list_scrolls_by_key_and_keeps_the_chosen_one_in_view)
{
    extern const ls_tui_screen_t ls_scr_experiments;
    register_once(); ls_tui_screen_register(&ls_scr_experiments);
    ls_exp_register_builtin(); lr433_history_start(); sensor_fixture_quiet();
    lr433_msg_t m = { .proto = LR433_P_ACURITE_TOWER, .channel = 1, .battery_ok = 1,
        .temp_c = 12, .humidity = 62, .kpa = NAN, .rain_mm = NAN, .wind_ms = NAN };
    for (int i = 0; i < 24; ++i) {
        snprintf(m.id,sizeof(m.id),"page-%02d",i); sensor_fixture_heard(&m);
    }
    LS_CHECK(ls_tui_begin(1232,568));
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_experiments));
    ls_scr_experiments.key(LS_TK_ENTER,0); frame(2);
    LS_CHECK(grid_has("page-")); LS_CHECK(!(grid_has("page-00") && grid_has("page-23")));
    for (int i = 0; i < 40; ++i) ls_scr_experiments.key(LS_TK_UP,0);
    frame(2);
    char first[8] = "", id[8];
    for (int i = 0; i < 24; ++i) { snprintf(id,sizeof(id),"page-%02d",i); if (grid_has(id)) { strcpy(first,id); break; } }
    LS_CHECK(first[0]);
    for (int i = 0; i < 40; ++i) ls_scr_experiments.key(LS_TK_DOWN,0);
    frame(2);
    LS_CHECK(grid_has("page-") || grid_has("001"));
    LS_CHECK(!grid_has(first)); sensor_pixels("page-two",true);
    for (int i = 0; i < 40; ++i) ls_scr_experiments.key(LS_TK_UP,0);
    frame(2);
    LS_CHECK(grid_has(first));
    ls_scr_experiments.key(LS_TK_ESC,0); ls_scr_experiments.key(LS_TK_ESC,0); ls_tui_end();
}

LS_CASE(sensor_history_threshold_uses_haptics_without_audio_or_volume_change)
{
    extern const ls_tui_screen_t ls_scr_experiments;
    register_once(); LS_CHECK(ls_tui_begin(568, 1232));
    ls_scr_experiments.enter(); lr433_history_start();
    lr433_msg_t m = { .proto = LR433_P_AMBIENT_F007TH, .channel = 2, .battery_ok = 1,
        .temp_c = -18, .humidity = NAN, .kpa = NAN, .rain_mm = NAN, .wind_ms = NAN };
    strcpy(m.id, "alert-fixture"); lr433_history_receive(&m);
    uint8_t order[SH_SENSORS]; int count = lr433_history_list(order), slot = -1;
    static sh_sensor_t d;
    for (int i = 0; i < count; i++) if (lr433_history_copy(order[i], &d) && !strcmp(d.id, m.id)) slot = order[i];
    LS_CHECK(slot >= 0);
    const ls_opt_ctx_t *ctx = lr433_history_options(slot);
    lr433_history_name("FREEZER ALERT");
    ctx->opt[3].set(&ctx->opt[3], 1);
    sensor_hw_calls = sensor_volume_writes = 0;
    int volume = settings_get_volume();
    ls_notify_set_alerts(true, true);
    m.temp_c = -9; lr433_history_receive(&m); ls_notify_poll(-1);
    LS_CHECK(ls_notify_showing()); LS_EQ_INT(sensor_hw_calls, 1);
    LS_CHECK(!sensor_hw_ring); LS_CHECK(sensor_hw_vibe);
    LS_EQ_INT(sensor_volume_writes, 0); LS_EQ_INT(settings_get_volume(), volume);
    m.temp_c = -9.5f; lr433_history_receive(&m); ls_notify_poll(-1); LS_EQ_INT(sensor_hw_calls, 1);
    ctx->opt[1].set(&ctx->opt[1], 1);
    ls_notify_clear(); ls_tui_end();
}

/* ---------------------------------------------------------------- cases -- */

LS_CASE(landscape_renders_a_screen_worth_looking_at)
{
    LS_CHECK(ls_tui_begin(1232, 568));
    register_once();
    ls_tui_status_set("851.0125 MHz", "KBD Terminal Bay");
    ls_tui_screen_show(1);              /* P25 */
    ls_scr_p25.key(LS_TK_RIGHT, 0);
    ls_scr_p25.key(LS_TK_RIGHT, 0);     /* the spectrum page */
    frame(40);

    printf("\n===== LANDSCAPE, P25 SIGNAL =====\n");
    ls_tui_dump();

    /* Row 0 is the status bar, whose wordmark is the way HOME, the rest the page. */
    LS_CHECK_MSG(row_has(0, "< HOME"), "no way home on the status row");
    LS_CHECK_MSG(row_has(0, "KBD"), "the right status is missing");
    LS_CHECK_MSG(!row_has(1, "HOME"), "a tab strip over a sideways page");

    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    LS_CHECK_MSG(!row_has(rows - 1, "F10"), "key names on the last row");

    /* Landscape reaches the two top corners with the status row, which keeps
       its words out of the corner cells - and on this panel there are corner
       cells to keep out of, because a pad of zero would let this case prove
       nothing. */
    const int pad = ls_tui_corner_pad(0);
    LS_CHECK_MSG(pad > 0, "the status row has no corner padding on a rounded panel");
    char t[200];
    row_text(0, t, sizeof(t));
    for (int x = 0; x < pad; x++)
        LS_CHECK_MSG(t[x] == ' ' && t[cols - 1 - x] == ' ', "a word in corner cell %d: '%s'", x, t);
    ls_tui_end();
}

LS_CASE(portrait_renders_without_the_chrome_colliding)
{

    LS_CHECK(ls_tui_begin(568, 1232));
    register_once();
    ls_tui_status_set("851.0125 MHz", "KBD Terminal Bay");
    ls_tui_screen_show(1);
    frame(40);

    printf("\n===== PORTRAIT, P25 =====\n");
    ls_tui_dump();

    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);

    /* The wordmark is what gets dropped when 48 columns runs out, and the
       screen name and the right status are what must survive. */
    LS_CHECK_MSG(row_has(0, "P25") || row_has(0, "KBD"),
                 "portrait status row lost both the name and the status");

    char last[200];
    row_text(rows - 1, last, sizeof(last));
    LS_CHECK_MSG(strstr(last, "F10") == NULL && strstr(last, "F11") == NULL,
                 "portrait still draws a key legend: '%s'", last);

    /* The status row has no turn or help controls. */
    LS_CHECK_MSG(!row_has(0, "[R]"),
                 "portrait still draws a turn control in its status row");
    LS_CHECK_MSG(!row_has(0, "[?]"),
                 "portrait still draws a help control in its status row");

    /* And not in the corner cells, which is where the row's first
       control began before the report that the top bar's words ran into the
       round corners. This is the real inset at the real panel size, so the
       padding here is the padding the board draws. */
    const int pad = ls_tui_corner_pad(0);
    LS_CHECK_MSG(pad > 0, "a rounded panel with no corner padding");
    char top[200];
    row_text(0, top, sizeof(top));
    for (int x = 0; x < pad; x++)
        LS_CHECK_MSG(top[x] == ' ' && top[cols - 1 - x] == ' ',
                     "a word in corner cell %d of the status row: '%s'",
                     x, top);
    ls_tui_status_set_clock("14:32Z");
    frame(1);
    row_text(0, top, sizeof(top));
    LS_CHECK_MSG(!strncmp(top + pad, "14:32Z  ", 8),
                 "clock is not at the corner padding: '%s'", top);
    LS_CHECK(strstr(top, "[?") == NULL);
    ls_tui_status_set_clock("");
    ls_tui_end();
}

/* The portrait tab strip is a box, and what is written in a box sits in the
   middle of it.

   This was reported as "HOME, MESH, RADIOS and SET are still touching the
   bottom of the buttons" and fixed twice before this test existed, because
   the only check was to look at the panel. The strip drew two lines - the
   function-key number and the name - and centred the PAIR, but portrait is
   touch-first and passes no number, so the name was laid out as the second
   of two lines and came out a row low, hard against the bottom border.

   The measurement is deliberately dumb and does not know how tall the strip
   is: find the border above the names and the border below them, and require
   the same number of rows on each side. It fails for a name drawn on the
   bottom interior row, for one drawn on the top interior row, and for a strip
   whose interior is even and therefore has no middle to draw on. */

LS_CASE(the_portrait_tab_names_sit_in_the_middle_of_their_boxes)
{
    LS_CHECK(ls_tui_begin(568, 1232));
    register_once();
    ls_tui_screen_show(0);
    frame(4);

    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);

    /* A border row of the strip starts with the corner of the first tab. */
    int top = -1, bot = -1;
    for (int r = 1; r < rows && r < 16; r++) {
        char t[200];
        row_text(r, t, sizeof(t));
        if (t[0] != '+') continue;
        if (top < 0) top = r; else { bot = r; break; }
    }
    LS_CHECK_MSG(top >= 0 && bot > top,
                 "the portrait tab strip has no box to measure (top %d, bottom %d)",
                 top, bot);

    /* Every tab writes its name, and they all write it on the same row. */
    static const char *const NAMES[] = { "HOME", "P25", "SET", "REC" };
    int label = -1;
    for (int r = top + 1; r < bot; r++)
        if (row_has(r, NAMES[0])) { label = r; break; }
    LS_CHECK_MSG(label > 0, "no tab name between rows %d and %d", top, bot);

    for (unsigned i = 1; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        char t[200];
        row_text(label, t, sizeof(t));
        LS_CHECK_MSG(row_has(label, NAMES[i]),
                     "%s is not on the same row as %s: '%s'",
                     NAMES[i], NAMES[0], t);
    }

    const int above = label - top, below = bot - label;
    char t[200];
    row_text(label, t, sizeof(t));
    LS_CHECK_MSG(above == below,
                 "the tab names are %d row(s) below the top border and %d "
                 "above the bottom one: '%s'", above - 1, below - 1, t);

    ls_tui_end();
}

LS_CASE(every_screen_renders_something)
{
    /* Walk the tab strip and dump each one. The assertion is weak on purpose
       - the value here is the output - but a screen that renders an empty
       body is worth failing on. */
    LS_CHECK(ls_tui_begin(1232, 568));
    register_once();
    ls_tui_status_set("851.0125 MHz", "KBD Terminal Bay");

    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    tui_surface *sf = ls_tui_surface();

    for (int i = 0; i < ls_tui_screen_count(); i++) {
        ls_tui_screen_show(i);
        frame(20);

        printf("\n===== SCREEN %d =====\n", i);
        ls_tui_dump();

        /* Count non-blank cells in the body, below the chrome. */
        int ink = 0;
        for (int y = 2; y < rows - 1; y++)
            for (int x = 0; x < cols; x++)
                if (sf->back[(size_t)y * cols + x].ch != ' ') ink++;
        LS_CHECK_MSG(ink > 40, "screen %d drew only %d cells of body", i, ink);
    }
    ls_tui_end();
}

LS_CASE(the_status_title_changes_on_every_screen_switch)
{
    const int sizes[][2] = {{568, 1232}, {1232, 568}};
    for (int g = 0; g < 2; g++) {
        LS_CHECK(ls_tui_begin(sizes[g][0], sizes[g][1]));
        register_once();
        ls_tui_status_set("", "");
        ls_tui_status_set_clock("14:32Z");
        const int count = ls_tui_screen_count();
        for (int step = 0; step < count * 2; step++) {
            const int i = step < count ? step : count * 2 - 1 - step;
            ls_tui_screen_show(i);
            frame(1);
            char top[200];
            row_text(0, top, sizeof(top));
            LS_CHECK_MSG(row_has(0, ls_tui_screen_name(i)),
                         "screen %d has stale title: '%s'", i, top);
            LS_CHECK_MSG(!strncmp(top + ls_tui_corner_pad(0), "14:32Z  ", 8),
                         "clock moved from corner padding: '%s'", top);
            LS_CHECK(!row_has(0, "[?") && !row_has(0, "KEYS"));
        }
        ls_tui_status_set_clock("");
        ls_tui_end();
    }
}

LS_CASE(the_help_overlay_fits_the_screen_it_is_drawn_on)
{
    /* A fixed 46 columns against portrait's 48. Seeing it is the point. */
    LS_CHECK(ls_tui_begin(568, 1232));
    register_once();
    ls_tui_screen_show(0);

    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);

    LS_CHECK(ls_tui_router_key(LS_TK_F10, 0));
    frame(2);

    printf("\n===== PORTRAIT, KEY LIST =====\n");
    ls_tui_dump();

    bool found = false;
    for (int y = 0; y < rows && !found; y++) found = row_has(y, "TAP HERE");
    LS_CHECK_MSG(found, "the help did not appear");

    ls_tui_router_touch(1, 1);          /* close it */
    ls_tui_end();
}

/* ------------------------------------------------------------- daylight -- */

static bool grid_has(const char *needle)
{
    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    for (int y = 0; y < rows; y++)
        if (row_has(y, needle)) return true;
    return false;
}

/* THE PIXELS THE CHROME OWNS OUTSIDE ITS OWN TEXT.

   The grid keeps its words out of the rounded corners; the bar behind those
   words has to run back out past them to the glass, or it reads as a border
   that has been pulled inside a black frame. Two pieces:

     - the END CAPS beside the bar's row, from the arc to where the words are
       allowed to start. These lie over real grid cells, which is why the
       ground checks below have to skip them: the router deliberately leaves
       those cells blank so this can paint them.
     - the MARGIN BAND beyond the bar's row, outside the grid altogether.
       Filling the caps and not the strip above them leaves the bar floating
       a cell below the top edge, which is the same defect one axis over.

   Only the top bar exists: the last row belongs to whatever screen is up.
   Everything this does NOT claim still has
   to be plain ground, including the invisible corners, so the two checks
   below catch it if this and paint_bar_ends ever drift apart. */
static bool bar_end_pixel(int x,int y)
{
    int cols,rows,cw,ch;ls_tui_geometry(&cols,&rows,&cw,&ch);
    const bool wide=ls_tui_is_wide();
    /* Logical coordinates: the panel is rotated in the wide posture. */
    const int sw=wide?NATIVE_H:NATIVE_W, sh=wide?NATIVE_W:NATIVE_H;
    const bool cw_turn = ls_tui_native_turn() >= 0;
    const int lx = !wide ? x : cw_turn ? NATIVE_H-1-y : y;
    const int ly = !wide ? y : cw_turn ? x : NATIVE_W-1-x;
    const int ox=(sw-cols*cw)/2, oy=(sh-rows*ch)/2;
    const int radius=ls_tui_corner_radius();

    /* The status row rasterises centred in the taller band painted for it, so
       the words do not start at the row's nominal top. Derived here
       independently of ls_tui.c on purpose: if the two ever drift apart that
       is the bug this check exists to catch. */
    const int top=oy-oy/2, bottom=top+ch;
    if(ly<0 || ly>=oy+ch) return false;
    /* Past the arc is off the glass, and nothing paints there. */
    const int inset=ls_tui_row_inset(ly,sh,radius);
    if(lx<inset || lx>=sw-inset) return false;
    /* Inside the bar's own row the words own the middle. */
    const int pad=ls_tui_corner_pad(0);
    return !(ly>=top && ly<bottom && lx>=ox+pad*cw && lx<ox+(cols-pad)*cw);
}

static void check_bar_ends(void)
{
    int checked=0,wrong=0;
    const ls_tui_theme_t *theme=ls_tui_active_theme();
    for(int y=0;y<NATIVE_H;y++) for(int x=0;x<NATIVE_W;x++) {
        if(!bar_end_pixel(x,y)) continue;
        const uint16_t want=theme->palette[TUI_CYAN];
        checked++;
        if(g_fb[(size_t)y*NATIVE_W+x]!=want) wrong++;
    }
    /* A posture that claimed none at all is exactly the bug, and a floor of
       zero would not have noticed it. */
    LS_CHECK_MSG(checked>500,"only %d chrome pixels outside the words",checked);
    LS_EQ_INT(wrong,0);
}

/* Every native pixel not under a cell, and how many of them are not `want`. */
static void margin_check(uint16_t want, int *margin, int *wrong)
{
    *margin = *wrong = 0;
    for (int y = 0; y < NATIVE_H; y++)
        for (int x = 0; x < NATIVE_W; x++) {
            if (ls_tui_pixel_to_cell(x, y, NULL, NULL) || bar_end_pixel(x,y)) continue;
            (*margin)++;
            if (g_fb[(size_t)y * NATIVE_W + x] != want) (*wrong)++;
        }
}

/* Every pixel of every presented blank cell on the ground, and how many are
   not `want`. */
static void blank_check(uint16_t want, int *blank, int *wrong)
{
    tui_surface *sf = ls_tui_surface();
    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    *blank = *wrong = 0;
    for (int y = 0; y < NATIVE_H; y++)
        for (int x = 0; x < NATIVE_W; x++) {
            int c, r;
            if (!ls_tui_pixel_to_cell(x, y, &c, &r) || bar_end_pixel(x,y)) continue;
            const tui_cell *cell = &sf->back[(size_t)r * cols + c];
            if (cell->ch != ' ' || TUI_ATTR_BG(cell->attr) != TUI_BLACK) continue;
            (*blank)++;
            if (g_fb[(size_t)y * NATIVE_W + x] != want) (*wrong)++;
        }
}

LS_CASE(daylight_whitens_the_ground_and_the_margin_and_off_gives_black_back)
{
    static const char *const LABELS[] = {
        "Volume", "Brightness", "Mute", "Screen lock", "Rotate lock", "DISPLAY", "SOUND", "POWER",
    };
    static const int SIZE[2][2] = { { 568, 1232 }, { 1232, 568 } };

    for (int s = 0; s < 2; s++) {
        const char *posture = s ? "landscape" : "portrait";
        ls_tui_set_theme(ls_tui_theme_at(0));
        ls_tui_set_daylight(false);
        LS_CHECK(ls_tui_begin(SIZE[s][0], SIZE[s][1]));
        register_once();
        ls_tui_screen_show(2);                          /* SET */
        frame(3);

        /* The real grid, not a test pane: every box of the first page. */
        for (unsigned i = 0; i < sizeof(LABELS) / sizeof(LABELS[0]); i++)
            LS_CHECK_MSG(grid_has(LABELS[i]), "%s SET has no '%s' box",
                         posture, LABELS[i]);

        int margin, wrong, blank, bwrong;
        check_bar_ends();
        margin_check(0x0000, &margin, &wrong);
        LS_CHECK_MSG(margin > 0, "%s: no margin outside the grid to test", posture);
        LS_EQ_INT(0, wrong);

        ls_tui_set_daylight(true);
        frame(2);
        check_bar_ends();
        margin_check(0xFFFF, &margin, &wrong);
        LS_CHECK_MSG(wrong == 0, "%s: %d of %d margin pixels are not white "
                     "in Daylight", posture, wrong, margin);
        blank_check(0xFFFF, &blank, &bwrong);
        LS_CHECK_MSG(blank > 0 && bwrong == 0, "%s: %d of %d blank-cell pixels "
                     "are not white in Daylight", posture, bwrong, blank);
        LS_CHECK(ls_tui_get_theme() == ls_tui_theme_at(0));
        LS_CHECK(ls_tui_active_theme() == &ls_theme_daylight);

        printf("\n===== %s, SET, DAYLIGHT =====\n", s ? "LANDSCAPE" : "PORTRAIT");
        ls_tui_dump();

        ls_tui_set_daylight(false);
        frame(2);
        check_bar_ends();
        margin_check(0x0000, &margin, &wrong);
        LS_CHECK_MSG(wrong == 0, "%s: %d margin pixels stayed white after "
                     "Daylight went off", posture, wrong);
        blank_check(0x0000, &blank, &bwrong);
        LS_EQ_INT(0, bwrong);
        ls_tui_end();
    }
}

/* Each 5- or 6-bit channel of `px` lies between the same channel of a and b. */
static bool between565(uint16_t px, uint16_t a, uint16_t b)
{
    static const int SHIFT[3] = { 11, 5, 0 }, MASK[3] = { 0x1F, 0x3F, 0x1F };
    for (int i = 0; i < 3; i++) {
        const int p = (px >> SHIFT[i]) & MASK[i];
        const int x = (a >> SHIFT[i]) & MASK[i], y = (b >> SHIFT[i]) & MASK[i];
        if (p < (x < y ? x : y) || p > (x > y ? x : y)) return false;
    }
    return true;
}

LS_CASE(alternating_attributes_reuse_ramps_until_the_palette_changes)
{
    /* Peak counters are only captured when elapsed time is nonzero. */
    ls_shim_time_live(1);
    ls_tui_set_theme(ls_tui_theme_at(0));
    ls_tui_set_daylight(false);
    LS_CHECK(ls_tui_begin(568, 1232));
    tui_surface *sf = ls_tui_surface();
    tui_rect all = tui_surface_rect(sf);
    for (int c = 3; c < 30; ++c)
        tui_put_char(sf, all, c, 5, 'W', TUI_ATTR(c & 1 ? TUI_RED : TUI_GREEN, TUI_BLACK));
    ls_tui_present();
    ls_tui_peak_cost(NULL, NULL, NULL, NULL);
    ls_tui_invalidate();
    LS_CHECK(ls_tui_present() > 0);
    uint32_t ramps = UINT32_MAX;
    ls_tui_peak_cost(NULL, NULL, NULL, &ramps);
    LS_EQ_UINT(ramps, 0);
    /* Daylight changes the palette without changing attribute bytes. */
    ls_tui_set_daylight(true);
    ls_tui_present();
    ls_tui_peak_cost(NULL, NULL, NULL, &ramps);
    LS_CHECK(ramps > 0 && ramps <= 256);
    ls_tui_set_daylight(false);
    ls_tui_end();
    ls_shim_time_live(0);
}

LS_CASE(a_glyph_blends_toward_its_own_ground_in_either_polarity)
{

    for (int day = 0; day < 2; day++) {
        ls_tui_set_theme(ls_tui_theme_at(0));
        ls_tui_set_daylight(day != 0);
        LS_CHECK(ls_tui_begin(568, 1232));
        tui_surface *sf = ls_tui_surface();
        const tui_rect all = tui_surface_rect(sf);
        tui_fill(sf, all, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        tui_put_char(sf, all, 5, 5, 'W', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        ls_tui_present();

        const ls_tui_theme_t *t = ls_tui_active_theme();
        const uint16_t ink = t->palette[TUI_RED | TUI_BRIGHT], ground = t->palette[0];
        int n_ground = 0, n_ink = 0, n_between = 0, n_outside = 0;
        for (int y = 0; y < NATIVE_H; y++)
            for (int x = 0; x < NATIVE_W; x++) {
                int c, r;
                if (!ls_tui_pixel_to_cell(x, y, &c, &r) || c != 5 || r != 5) continue;
                const uint16_t px = g_fb[(size_t)y * NATIVE_W + x];
                if (px == ground)                   n_ground++;
                else if (px == ink)                 n_ink++;
                else if (between565(px, ink, ground)) n_between++;
                else                                n_outside++;
            }
        LS_CHECK_MSG(n_ground > 0 && n_ink > 0 && n_between > 0,
                     "%s: the glyph drew %d ground, %d ink and %d edge pixels",
                     day ? "Daylight" : "Terminal Bay", n_ground, n_ink, n_between);
        LS_CHECK_MSG(n_outside == 0,
                     "%s: %d pixels of the glyph are not between its ink and "
                     "its own ground", day ? "Daylight" : "Terminal Bay", n_outside);
        ls_tui_end();
    }
    ls_tui_set_daylight(false);
}

LS_CASE(the_blitter_keeps_the_chosen_theme_under_daylight)
{

    const ls_tui_theme_t *amber = ls_tui_theme_by_name("Amber");
    LS_CHECK(amber != NULL);
    if (!amber) return;

    ls_tui_set_theme(amber);
    ls_tui_set_daylight(true);
    LS_CHECK(ls_tui_daylight());
    LS_CHECK(ls_tui_get_theme() == amber);
    LS_CHECK(ls_tui_active_theme() == &ls_theme_daylight);

    /* F9 through the real router: the theme underneath steps, Daylight stays. */
    ls_tui_router_key(LS_TK_F9, 0);
    const ls_tui_theme_t *stepped = ls_tui_get_theme();
    LS_CHECK_MSG(stepped == ls_tui_theme_next(amber),
                 "F9 under Daylight did not step the theme underneath");
    LS_CHECK_MSG(ls_tui_daylight(), "F9 turned Daylight off");
    LS_CHECK(ls_tui_active_theme() == &ls_theme_daylight);

    ls_tui_set_daylight(false);
    LS_CHECK_MSG(ls_tui_active_theme() == stepped,
                 "Daylight off did not give back the theme stepped to under it");

    /* Handing Daylight to the theme setter is the toggle, not a choice. */
    ls_tui_set_theme(&ls_theme_daylight);
    LS_CHECK(ls_tui_daylight());
    LS_CHECK(ls_tui_get_theme() == stepped);

    ls_tui_set_daylight(false);
    ls_tui_set_theme(ls_tui_theme_at(0));
}

/* Immersive pictures own the first and last rows, including pixels that
   normally separate a centered status label from the next row. */
LS_CASE(immersive_image_uses_contiguous_rows_in_both_postures)
{
    for (int posture = 0; posture < 3; ++posture) {
        const bool wide = posture != 0, cw_turn = posture != 2;
        ls_tui_set_rotation_cw(cw_turn);
        const int sw = wide ? NATIVE_H : NATIVE_W;
        const int sh = wide ? NATIVE_W : NATIVE_H;
        ls_tui_set_daylight(false);
        LS_CHECK(ls_tui_begin(sw, sh));
        register_once();
        ls_tui_screen_show(2);
        frame(3);
        check_bar_ends();

        int cols, rows, cw, ch;
        ls_tui_geometry(&cols, &rows, &cw, &ch);
        tui_surface *sf = ls_tui_surface();
        tui_rect all = tui_surface_rect(sf);
        uint16_t pixels[256 * 3];
        LS_CHECK(rows <= 256);
        ls_tui_screen_set_full(true);
        for (int pass = 0; pass < 2; ++pass) {
            for (int r = 0; r < rows * 3; ++r) pixels[r] = (uint16_t)(0x1234 + r + pass);
            tui_fill(sf, all, LS_TUI_IMAGE_CELL, 0);
            if (pass) ls_tui_image_ring(all, pixels, 3, rows, 1, 1, -1, -1, 1 + pass);
            else ls_tui_image(all, pixels, 3, rows, 1 + pass);
            ls_tui_present();
            int wrong = 0;
            for (int y = 0; y < sh; ++y) for (int x = 0; x < sw; ++x) {
                const int u = !wide ? x : cw_turn ? y : sh - 1 - y;
                const int v = !wide ? y : cw_turn ? sw - 1 - x : x;
                const int inset = ls_tui_row_inset(v, NATIVE_H, ls_tui_corner_radius());
                const int sx = (x*3/sw + pass) % 3, sy = (y*rows/sh + pass) % rows;
                const uint16_t want = u < inset || u >= NATIVE_W-inset ? 0 : pixels[sy*3+sx];
                wrong += g_fb[(size_t)v * NATIVE_W + u] != want;
            }
            int tx, ty;
            LS_CHECK(ls_tui_pixel_to_cell(0, NATIVE_H / 2, &tx, &ty));
            LS_CHECK(wide ? ty == (cw_turn ? 0 : rows-1) : tx == 0);
            int gx, gy;
            LS_CHECK(ls_tui_pixel_to_grid(0, NATIVE_H / 2, &gx, &gy));
            LS_CHECK(wide ? gy == (cw_turn ? 0 : rows*ch-1) : gx == 0);
            LS_CHECK_MSG(wrong == 0, "posture=%d pass=%d mismatched pixels=%d", posture, pass, wrong);
        }
        ls_tui_image(tui_rect_make(0,0,0,0), NULL, 0, 0, 0);
        ls_tui_screen_set_full(false);
        frame(3);
        check_bar_ends();
        ls_tui_end();
    }
    ls_tui_set_rotation_cw(true);
}

LS_CASE(pixel_map_updates_only_changed_cells_and_text_covers_it)
{
    for (int wide = 0; wide < 2; wide++) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        tui_surface *sf = ls_tui_surface();
        const tui_rect area = tui_rect_make(3, 10, 4, 2);
        uint16_t pixels[8] = {0x1234, 0x2345, 0x3456, 0x4567, 0x5678, 0x6789, 0x789a, 0x89ab};
        tui_fill(sf, tui_surface_rect(sf), ' ', 0);
        tui_fill(sf, area, LS_TUI_IMAGE_CELL, 0);
        ls_tui_image(area, pixels, 4, 2, 1);
        ls_tui_present();
        int checked = 0;
        for (int y = 0; y < NATIVE_H; y++) for (int x = 0; x < NATIVE_W; x++) {
            int c, r;
            if (!ls_tui_pixel_to_cell(x, y, &c, &r) || c < 3 || c >= 7 || r < 10 || r >= 12) continue;
            LS_EQ_UINT(pixels[(r - 10) * 4 + c - 3], g_fb[(size_t)y * NATIVE_W + x]);
            checked++;
        }
        LS_CHECK(checked > 0);
        LS_EQ_INT(0, ls_tui_present());
        pixels[0] = 0xf800;
        ls_tui_image(area, pixels, 4, 2, 2);
        LS_EQ_INT(1, ls_tui_present());
        tui_put_char(sf, area, 3, 10, 'A', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        LS_EQ_INT(1, ls_tui_present());
        pixels[0] = 0x07e0;
        ls_tui_image(area, pixels, 4, 2, 3);
        LS_EQ_INT(0, ls_tui_present());
        tui_put_char(sf, area, 3, 10, LS_TUI_IMAGE_CELL, 0);
        LS_EQ_INT(1, ls_tui_present());
        ls_tui_end();
    }
}

/* A present hands the panel only the native rows it wrote, and skipping the
   bar ends when nothing about them changed must leave exactly the pixels a
   full repaint would: one changed cell, then the whole frame compared. */
static uint16_t g_ref[NATIVE_W * NATIVE_H];

LS_CASE(p25_home_switch_diffs_match_full_repaint_in_both_postures)
{
    register_once();
    int saved_font = ls_tui_font_index(), saved_corner = ls_tui_corner_radius();
    ls_tui_set_font_index(0);
    ls_tui_set_corner_radius(72);
    for (int wide = 0; wide < 2; ++wide) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        ls_tui_set_theme(&ls_theme_terminal_bay);
        ls_tui_set_daylight(false);
        for (int signal = 0; signal < 2; ++signal) {
            ls_tui_screen_show(1);
            ls_scr_p25.key(LS_TK_CHAR, signal ? '2' : '1');
            frame(3);
            ls_tui_screen_show(0);
            ls_tui_router_draw(ls_tui_surface());
            int diff = ls_tui_present();
            int cols, rows;
            ls_tui_geometry(&cols, &rows, NULL, NULL);
            LS_CHECK(diff > 0 && diff < cols * rows);
            memcpy(g_ref, g_fb, sizeof(g_fb));
            /* Same HOME cell grid, with a forced full rasterization. */
            ls_tui_invalidate();
            LS_EQ_INT(ls_tui_present(), cols * rows);
            LS_CHECK(memcmp(g_fb, g_ref, sizeof(g_fb)) == 0);
            printf("switch %s P25 %s -> HOME: %d/%d cells, pixels identical\n",
                   wide ? "landscape" : "portrait", signal ? "signal" : "decode",
                   diff, cols * rows);
            sensor_pixels(signal ? "switch-signal-home" : "switch-decode-home", wide);
            /* Both directions opt in, so also verify the return to P25. */
            ls_tui_screen_show(1);
            ls_tui_router_draw(ls_tui_surface());
            diff = ls_tui_present();
            LS_CHECK(diff > 0 && diff < cols * rows);
            memcpy(g_ref, g_fb, sizeof(g_fb));
            ls_tui_invalidate();
            /* The P25 pull bars are submitted anew on every draw. */
            ls_tui_router_draw(ls_tui_surface());
            LS_EQ_INT(ls_tui_present(), cols * rows);
            LS_CHECK(memcmp(g_fb, g_ref, sizeof(g_fb)) == 0);
        }
        ls_tui_end();
    }
    ls_tui_set_font_index(saved_font);
    ls_tui_set_corner_radius(saved_corner);
}

LS_CASE(present_writes_back_only_changed_rows_and_matches_a_full_repaint)
{
    register_once();
    for (int wide = 0; wide < 2; wide++) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        ls_tui_screen_show(0);
        frame(3);
        int cols = 0, rows = 0, cw = 0, ch = 0;
        ls_tui_geometry(&cols, &rows, &cw, &ch);
        tui_surface *sf = ls_tui_surface();

        /* Only one cell, in the middle of the grid, differs from last frame. */
        ls_tui_router_draw(sf);
        const int mc = cols / 2, mr = rows / 2;
        tui_put_char(sf, tui_surface_rect(sf), mc, mr, '@',
                     TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLUE));
        g_rows_y0 = g_rows_y1 = -1;
        LS_EQ_INT(1, ls_tui_present());
        LS_CHECK(g_rows_y0 >= 0);
        LS_CHECK(g_rows_y1 - g_rows_y0 <= (wide ? cw : ch));
        memcpy(g_ref, g_fb, sizeof(g_fb));

        /* The same grid painted from nothing. */
        memset(g_fb, 0x5A, sizeof(g_fb));
        ls_tui_end();
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        sf = ls_tui_surface();
        ls_tui_router_draw(sf);
        tui_put_char(sf, tui_surface_rect(sf), mc, mr, '@',
                     TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLUE));
        ls_tui_present();
        size_t bad = 0;
        for (size_t i = 0; i < (size_t)NATIVE_W * NATIVE_H; i++)
            if (g_fb[i] != g_ref[i]) bad++;
        LS_EQ_UINT(0, bad);
        ls_tui_end();
    }
}

static bool keyboard_light=true;
bool settings_get_keyboard_light(void) { return keyboard_light; }
/* Where the LoRa radio is wired (ls_lora_port.c): nothing saved unless a test saves it. */
static uint64_t fk_port_a, fk_port_b;
static bool fk_port_have;
bool settings_get_lora_port(uint64_t *a, uint64_t *b)
{
    if (!fk_port_have) return false;
    *a = fk_port_a;
    *b = fk_port_b;
    return true;
}
bool settings_set_lora_port(uint64_t a, uint64_t b) { fk_port_a = a; fk_port_b = b; fk_port_have = true; return true; }
void settings_set_keyboard_light(bool on) { keyboard_light=on; }
int ls_keypad_backlight(bool on) { (void)on; return 0; }

bool ls_track_rec_running(void) { return false; }

/* The radio panel shows system volume; this dump does not run audio. */
int audio_volume_get(void) { return 60; }
void audio_volume_set(int v) { (void)v; sensor_volume_writes++; }
void audio_volume_preview(int v) { (void)v; }
/* A slider drag on P25's GAIN moves the receiver through this. */
void p25_request_gain(int tenths) { (void)tenths; }
bool audio_is_muted(void) { return false; }
void audio_toggle_mute(void) {}

/* scr_p25.c gained a profile picker, which reaches the PROGRAM session.  That
   session lives in p25_program_sd.c, which the bench deliberately does not
   link - a host test that really loaded a profile off a card would be lying
   about what it exercised.  NULL here is the same first-run empty state a
   board shows before any profile has been read. */
#include "p25_program.h"
const char *ls_freq_mode_name(uint8_t mode) { (void)mode; return ""; }
const p25_program_t *p25_program_session(void) { return NULL; }
bool p25_program_request_reload_path(const char *path)
{ (void)path; return false; }
int p25_program_last_auto(int set) { return set < 0 ? 1 : set; }

LS_CASE(all_braille_patterns_render_eight_unicode_dots_in_both_postures)
{
    /* Independent expected slot bit order and pixel bounds; test the real blitter. */
    const unsigned bits[4][2]={{1,8},{2,16},{4,32},{64,128}};
    for(int wide=0;wide<2;wide++) {
        LS_CHECK(ls_tui_begin(wide?1232:568,wide?568:1232));
        ls_tui_set_font_index(0); ls_tui_set_theme(&ls_theme_terminal_bay); ls_tui_set_daylight(false);
        tui_surface *sf=ls_tui_surface();
        int cols,rows,cw,ch;ls_tui_geometry(&cols,&rows,&cw,&ch);
        tui_fill(sf,tui_surface_rect(sf),' ',0);
        for(unsigned pattern=0;pattern<256;pattern++) {
            int c=3+pattern%16,r=10+pattern/16;
            sf->back[r*cols+c]=(tui_cell){0x2800+pattern,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK)};
        }
        ls_tui_present();
        const int lw=wide?1232:568,lh=wide?568:1232;
        int ox=(lw-cols*cw)/2,oy=(lh-rows*ch)/2;
        uint16_t fg=ls_theme_terminal_bay.palette[TUI_WHITE|TUI_BRIGHT];
        uint16_t bg=ls_theme_terminal_bay.palette[TUI_BLACK];
        unsigned bad=0,checked=0;
        for(unsigned pattern=0;pattern<256;pattern++) for(int y=0;y<ch;y++) for(int x=0;x<cw;x++) {
            int sx=x*2/cw,sy=y*4/ch;
            int xa=sx*cw/2,xb=(sx+1)*cw/2,ya=sy*ch/4,yb=(sy+1)*ch/4;
            int dw=(xb-xa+1)/2,dh=(yb-ya+1)/2;
            int dx=x-xa-(xb-xa-dw)/2,dy=y-ya-(yb-ya-dh)/2;
            bool dot=(pattern&bits[sy][sx]) && dx>=0 && dx<dw && dy>=0 && dy<dh;
            int px=ox+(3+pattern%16)*cw+x,py=oy+(10+pattern/16)*ch+y;
            size_t i=wide?(size_t)(lw-1-px)*NATIVE_W+py:(size_t)py*NATIVE_W+px;
            if(g_fb[i]!=(dot?fg:bg)) bad++;
            checked++;
        }
        LS_CHECK(checked>0);LS_EQ_UINT(0,bad);
        LS_EQ_INT(0,ls_tui_present());
        ls_tui_end();
    }
}

LS_CASE(mosaic_blocks_keep_every_pixel_in_native_scan_order)
{
    const int saved_font = ls_tui_font_index();
    ls_tui_set_font_index(0);
    ls_tui_set_theme(&ls_theme_terminal_bay);
    ls_tui_set_daylight(false);
    const uint8_t attr = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint16_t fg = ls_theme_terminal_bay.palette[TUI_WHITE | TUI_BRIGHT];
    const uint16_t bg = ls_theme_terminal_bay.palette[TUI_BLACK];
    for (int posture = 0; posture < 3; posture++) {
        const int w = posture ? NATIVE_H : NATIVE_W;
        const int h = posture ? NATIVE_W : NATIVE_H;
        ls_tui_set_rotation_cw(posture != 2);
        LS_CHECK(ls_tui_begin(w, h));
        tui_surface *sf = ls_tui_surface();
        tui_frame_begin(sf);
        int cw, ch;
        ls_tui_geometry(NULL, NULL, &cw, &ch);
        const int ox = (w - sf->w * cw) / 2, oy = (h - sf->h * ch) / 2;
        for (int i = 0; i < 80; i++) {
            const char glyph = i < 16 ? (char)(0x80 | i) : LS_TUI_SEXT(i - 16);
            sf->back[(10 + i / 16) * sf->w + 3 + i % 16] = (tui_cell){.ch = glyph, .attr = attr};
        }
        ls_tui_present();
        for (int i = 0; i < 80; i++) {
            const int mask = i < 16 ? i : i - 16;
            for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
                const int band = i < 16 ? y >= ch / 2 : (y >= ch / 3) + (y >= 2 * ch / 3);
                const int bit = 2 * band + (x >= cw / 2);
                const int px = ox + (3 + i % 16) * cw + x, py = oy + (10 + i / 16) * ch + y;
                size_t index = (size_t)py * NATIVE_W + px;
                if (posture == 1) index = (size_t)(w - 1 - px) * NATIVE_W + py;
                if (posture == 2) index = (size_t)px * NATIVE_W + h - 1 - py;
                LS_EQ_UINT(mask & (1 << bit) ? fg : bg, g_fb[index]);
            }
        }
        ls_tui_end();
    }
    ls_tui_set_rotation_cw(true);
    ls_tui_set_font_index(saved_font);
}

LS_CASE(basemap_palette_switches_preserve_overlays_and_release_cleanly)
{
    LS_CHECK(ls_tui_begin(568,1232));
    ls_tui_set_theme(&ls_theme_terminal_bay);ls_tui_set_daylight(false);
    tui_surface *sf=ls_tui_surface();tui_rect area={3,10,3,1};
    uint16_t colours[16]={0};colours[15]=0x1234;
    tui_fill(sf,tui_surface_rect(sf),' ',0);
    tui_fill(sf,area,LS_TUI_QUAD(1,1,1,1),TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    ls_tui_basemap(sf,area,colours);
    /* An overlay replaces a recorded basemap cell with a distinct symbol. */
    ls_tui_put_glass(sf,area,4,10,0x28a5,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    LS_EQ_INT(0x28a5,sf->back[10*sf->w+4].ch);
    ls_tui_present();memcpy(g_ref,g_fb,sizeof(g_fb));
    LS_EQ_INT(0,ls_tui_present());
    colours[15]=0x5678;
    /* Refresh clean base, replace the overlay again, then diff-present. */
    tui_fill(sf,area,LS_TUI_QUAD(1,1,1,1),TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    ls_tui_basemap(sf,area,colours);
    ls_tui_put_glass(sf,area,4,10,0x28a5,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    /* The two basemap cells and the overlay, whose ground is the basemap's. */
    LS_EQ_INT(3,ls_tui_present());
    LS_CHECK(memcmp(g_ref,g_fb,sizeof(g_fb))!=0);
    memcpy(g_ref,g_fb,sizeof(g_fb));ls_tui_invalidate();ls_tui_present();
    LS_CHECK(memcmp(g_ref,g_fb,sizeof(g_fb))==0);
    ls_tui_basemap(NULL,(tui_rect){0},NULL);
    /* Released: all three go back to the theme's colours. */
    LS_EQ_INT(3,ls_tui_present());
    ls_tui_end();
}

LS_CASE(switch_frames_keep_the_entire_status_band_painted)
{
    const ls_gauge_t battery = {.present=true, .percent=95, .millivolts=4145};
    ls_shim_gauge(&battery);
    register_once();
    const int targets[] = {0, 1, 2, 3};
    int saved_font = ls_tui_font_index(), saved_corner = ls_tui_corner_radius();
    ls_tui_set_font_index(0);
    ls_tui_set_corner_radius(72);
    for (int wide = 0; wide < 2; wide++) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        ls_tui_status_set_clock("12:34Z");
        ls_tui_status_set("", "");
        ls_tui_set_theme(&ls_theme_terminal_bay);
        ls_tui_set_daylight(false);
        for (int d = 0; d < 4; d++) {
            const int dest = targets[d];
            ls_tui_screen_show(targets[(d + 1) % 4]);
            frame(1);
            ls_tui_screen_show(dest);
            ls_anim_start(LS_ICON_WAVE, ls_tui_screen_name(dest), TUI_CYAN);
            for (int f = 0; f < 14; f++) {
                ls_shim_time_advance(20000);
                frame(1);
                tui_surface *sf = ls_tui_surface();
                const int pad = ls_tui_corner_pad(0);
                for (int x = pad; x < sf->w - pad; x++) {
                    LS_EQ_INT(TUI_ATTR_BG(sf->back[x].attr), TUI_CYAN);
                    LS_CHECK(sf->back[x].ch != 0);
                }
                LS_CHECK(row_has(0, "12:34Z"));
                check_bar_ends();
                /* A diff must render every pixel just as a fresh full raster. */
                memcpy(g_ref, g_fb, sizeof(g_fb));
                ls_tui_invalidate();
                /* The P25 pull bars are submitted anew on every draw. */
                if (dest == 1 && !ls_anim_active()) ls_tui_router_draw(sf);
                ls_tui_present();
                LS_CHECK(memcmp(g_ref, g_fb, sizeof(g_fb)) == 0);
                if (dest == 1 && (f == 0 || f == 12))
                    sensor_pixels(f == 0 ? "transition-first" : "transition-done", wide);
            }
        }
        ls_tui_end();
    }
    ls_tui_status_set_clock("");
    ls_shim_gauge(NULL);
    ls_tui_set_font_index(saved_font);
    ls_tui_set_corner_radius(saved_corner);
}

LS_CASE(bar_end_caps_are_drawn_in_the_bar_colour_not_black)
{
    /* A black cap is blitted black, and on a full redraw that happens many
       milliseconds before paint_bar_ends covers it, so the glass shows black
       boxes at both ends of the status row while moving through the UI.
       Checked in the grid, because the finished frame is already right. */
    const ls_gauge_t battery = {.present=true, .percent=95, .millivolts=4145};
    ls_shim_gauge(&battery);
    register_once();
    int saved_corner = ls_tui_corner_radius();
    ls_tui_set_corner_radius(72);
    for (int wide = 0; wide < 2; wide++) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        ls_tui_status_set_clock("02:07Z");
        for (int d = 0; d < 4; d++) {
            ls_tui_screen_show(d);
            frame(1);
            tui_surface *sf = ls_tui_surface();
            const int pad = ls_tui_corner_pad(0);
            LS_CHECK(pad > 0);
            int black = 0;
            for (int x = 0; x < sf->w; x++) {
                if (x >= pad && x < sf->w - pad) continue;
                if (TUI_ATTR_BG(sf->back[x].attr) != TUI_CYAN) black++;
            }
            LS_CHECK_MSG(black == 0, "%s screen %d: %d end-cap cells of the status row are not bar coloured",
                         wide ? "landscape" : "portrait", d, black);
        }
        ls_tui_end();
    }
    ls_tui_status_set_clock("");
    ls_shim_gauge(NULL);
    ls_tui_set_corner_radius(saved_corner);
}

LS_CASE(transition_ring_times_animation_handover_and_wraps)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    ls_anim_cancel();
    ls_tui_screen_show(0);
    frame(1);
    ls_shim_time_live(0);
    for (int i = 0; i < 10; i++) {
        ls_shim_time_set(1000000 + i * 1000000);
        ls_tui_screen_show(i % 2 ? 0 : 1);
        ls_anim_start(LS_ICON_WAVE, "TEST", TUI_CYAN);
        /* Seven decoration frames at 40 ms, then the real body at 280 ms.
           Presentation accounting must stop at the first body frame. */
        for (int f = 0; f < 8; f++) {
            ls_tui_router_draw(ls_tui_surface());
            ls_shim_time_advance(40000);
            /* This loop stands in for ls_tui_present(), so it owes the same
               two acknowledgements the real one makes. */
            ls_tui_transition_present(40000, 100 + f, 300);
            ls_anim_presented();
        }
    }
    ls_tui_transition_t t[8];
    LS_EQ_INT(ls_tui_transitions(t), 8);
    for (int i = 0; i < 8; i++) {
        LS_EQ_INT(t[i].from, i % 2 ? 1 : 0);
        LS_EQ_INT(t[i].to, i % 2 ? 0 : 1);
        LS_EQ_INT(t[i].first_us, 40000);
        LS_EQ_INT(t[i].last_us, 320000);
        LS_EQ_INT(t[i].frames, 8);
        LS_EQ_INT(t[i].worst_us, 40000);
        LS_EQ_INT(t[i].worst_cells, 107);
        LS_EQ_INT(t[i].writeback_us, 2400);
        LS_EQ_INT(t[i].worst_writeback_us, 300);
        LS_EQ_INT(t[i].worst_draw_us, 0);
        LS_EQ_INT(t[i].worst_raster_us, 39700);
        LS_CHECK(t[i].complete);
    }
    ls_shim_time_live(0);
    ls_tui_end();
}

static bool defer_transition_test(int index) { (void)index; return true; }
LS_CASE(transition_deferred_request_and_cancel_keep_request_timestamp)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    ls_anim_cancel();
    ls_tui_screen_show(0);
    frame(1);
    ls_shim_time_live(0);
    ls_shim_time_set(1000000);
    ls_tui_screen_set_dispatch_cb(defer_transition_test);
    ls_tui_screen_show(1);
    LS_EQ_INT(ls_tui_screen_current(), 0);
    ls_shim_time_advance(50000);
    ls_tui_screen_set_dispatch_cb(NULL);
    ls_tui_screen_show(1);
    ls_anim_start(LS_ICON_WAVE, "TEST", TUI_CYAN);
    ls_tui_router_draw(ls_tui_surface());
    ls_shim_time_advance(2000);
    ls_tui_transition_present(1000, 123, 200);
    uint32_t first = 0, body = 0;
    ls_tui_transition_first(1, &first, &body);
    LS_EQ_INT(first, 52000);
    LS_EQ_INT(body, 0);
    ls_anim_cancel();
    ls_shim_time_advance(10000);
    ls_tui_router_draw(ls_tui_surface());
    ls_shim_time_advance(3000);
    ls_tui_transition_present(1000, 456, 400);
    ls_tui_transition_first(1, &first, &body);
    LS_EQ_INT(first, 52000);
    LS_EQ_INT(body, 65000);
    ls_tui_transition_t t[8];
    const int n = ls_tui_transitions(t);
    LS_CHECK(n > 0);
    LS_EQ_INT(t[n-1].first_us, 52000);
    LS_EQ_INT(t[n-1].last_us, 65000);
    LS_EQ_INT(t[n-1].frames, 2);
    LS_EQ_INT(t[n-1].worst_us, 3000);
    LS_EQ_INT(t[n-1].worst_cells, 456);
    LS_CHECK(t[n-1].complete);
    /* Same-screen requests do not consume a ring slot. */
    ls_tui_screen_show(1);
    ls_tui_transitions(t);
    LS_EQ_INT(t[n-1].frames, 2);
    ls_shim_time_live(0);
    ls_tui_end();
}

/* THE OPENING MUST MOVE, NOT JUMP.

   The sweep opening puts one bright column across the pane at
   x = (w - 1) * phase / 11, so the column IS the phase and a reader of the
   screen can see what the animation did. A phase skipped shows up as a column
   that moved twice as far in one frame, which is what the old wall-clock
   pacing did under load and what the user was calling stuttery. */
static int sweep_column(tui_rect a)
{
    /* The top row only: the icon and the name sit in the middle of the pane
       and would otherwise be mistaken for the line. */
    tui_surface *sf = ls_tui_surface();
    int found = -1;
    for (int y = a.y; y < a.y + 2 && y < sf->h; y++)
        for (int x = a.x; x < a.x + a.w && x < sf->w; x++)
            if (sf->back[y * sf->w + x].ch == LS_TUI_BLOCK_LEFT && x > found)
                found = x;
    return found;
}

static bool draw_opening(tui_rect area)
{
    tui_surface *sf = ls_tui_surface();
    tui_frame_begin(sf);
    return ls_anim_draw(sf, area);
}

/* One drawn frame that reaches the panel. */
static int present_frame(tui_rect area)
{
    if (!draw_opening(area)) return -2;
    ls_anim_presented();
    return sweep_column(area);
}

/* Where the sweep stands at phase f, as ls_anim draws it. */
static int col_for(tui_rect a, int f) { return a.x + (a.w - 1) * f / 11; }

LS_CASE(the_opening_advances_one_phase_a_presented_frame_at_every_rate)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    const tui_rect area = tui_rect_make(0, 2, 40, 50);
    /* Idle, a comfortable rate, a loaded P25 decode, and irregular. */
    const int costs[] = {4000, 20000, 65000, 0};
    const int step_max = (area.w - 1) / (12 - 1) + 1;   /* one phase of travel */
    ls_shim_time_live(0);
    for (unsigned k = 0; k < sizeof(costs) / sizeof(costs[0]); ++k) {
        ls_shim_time_set(1000000);
        ls_anim_start(LS_ICON_PLANE, "FM", TUI_CYAN);
        int frames = 0, phases = 0, prev = -1;
        for (;;) {
            const int col = present_frame(area);
            if (col == -2) break;
            LS_CHECK_MSG(col >= 0, "cost %d: the opening drew no sweep", costs[k]);
            if (col != prev) {
                LS_CHECK_MSG(col > prev, "cost %d: the sweep went backwards, %d to %d",
                             costs[k], prev, col);
                /* Each presented decoration advances by at most one phase. */
                if (prev >= 0 && col != col_for(area, 11))
                    LS_CHECK_MSG(col - prev <= step_max,
                                 "cost %d: the sweep jumped %d cells, one phase is %d",
                                 costs[k], col - prev, step_max);
                prev = col;
                phases++;
            }
            /* Irregular: a long frame, a short one, a long one. */
            ls_shim_time_advance(costs[k] ? costs[k]
                                          : (frames % 3 == 0 ? 90000 : 8000));
            LS_CHECK_MSG(++frames <= 400, "cost %d: the opening never ended", costs[k]);
        }
        LS_CHECK_MSG(phases >= 3, "cost %d showed only %d phases", costs[k], phases);
        if (costs[k] == 4000 || costs[k] == 20000) LS_EQ_INT(phases, 12);
        LS_CHECK(!ls_anim_active());
        /* The first draw after the deadline belongs to the controls. */
        LS_CHECK_MSG(esp_timer_get_time() - 1000000 <= 250000 + 90000,
                     "cost %d ran for %lld us", costs[k],
                     (long long)(esp_timer_get_time() - 1000000));
    }
    ls_tui_end();
}

LS_CASE(opening_budget_expires_even_without_a_presented_frame)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    const tui_rect area = tui_rect_make(0, 2, 40, 50);
    ls_shim_time_live(0);
    ls_shim_time_set(1000000);
    ls_anim_start(LS_ICON_PLANE, "FM", TUI_CYAN);
    LS_CHECK(draw_opening(area));
    ls_shim_time_advance(249999);
    LS_CHECK(ls_anim_active());
    ls_shim_time_advance(1);
    LS_CHECK(!ls_anim_active());
    LS_CHECK(!draw_opening(area));
    /* A late acknowledgement cannot revive decoration past its budget. */
    ls_anim_presented();
    LS_CHECK(!ls_anim_active());
    ls_tui_end();
}

/* The first phase is held like any other: a 5 ms and a 10 ms frame show
   phase 0 again, and only the frame at 20 ms moves. */
LS_CASE(the_opening_holds_each_phase_including_the_first)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    const tui_rect area = tui_rect_make(0, 2, 40, 50);
    ls_shim_time_live(0);
    ls_shim_time_set(1000000);
    ls_anim_start(LS_ICON_PLANE, "FM", TUI_CYAN);

    const int at0 = present_frame(area);
    LS_CHECK(at0 >= 0);
    ls_shim_time_advance(5000);
    LS_EQ_INT(present_frame(area), at0);     /* 5 ms: still phase 0 */
    ls_shim_time_advance(5000);
    LS_EQ_INT(present_frame(area), at0);     /* 10 ms: still phase 0 */
    ls_shim_time_advance(10000);
    const int at20 = present_frame(area);    /* 20 ms: phase 1 */
    LS_CHECK_MSG(at20 > at0, "the first phase was not held: %d then %d", at0, at20);
    ls_shim_time_advance(5000);
    LS_EQ_INT(present_frame(area), at20);    /* and phase 1 is held in turn */
    ls_anim_cancel();
    ls_tui_end();
}

/* A frame the app loop draws and then throws away - compact_ui.cpp continues
   past ls_tui_present when a font change forces a regrid - must not advance
   the opening or refresh its stall clock. */
LS_CASE(a_drawn_frame_that_is_never_presented_changes_nothing)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    const tui_rect area = tui_rect_make(0, 2, 40, 50);
    ls_shim_time_live(0);
    ls_shim_time_set(1000000);
    ls_anim_start(LS_ICON_PLANE, "FM", TUI_CYAN);
    const int at0 = present_frame(area);
    LS_CHECK(at0 >= 0);

    /* Four discarded frames across more than a phase's hold. */
    for (int i = 0; i < 4; i++) {
        ls_shim_time_advance(30000);
        LS_CHECK(draw_opening(area));
        LS_EQ_INT(sweep_column(area), col_for(area, 1));
    }
    /* None of them counted: the next presented frame is still phase 1. */
    LS_EQ_INT(present_frame(area), col_for(area, 1));
    /* Two draws before one presentation commit one phase, not two. */
    ls_shim_time_advance(30000);
    LS_CHECK(draw_opening(area));
    LS_CHECK(draw_opening(area));
    ls_anim_presented();
    const int at2 = sweep_column(area);
    LS_EQ_INT(at2, col_for(area, 2));
    /* A second presentation with nothing drawn since commits nothing. */
    ls_shim_time_advance(30000);
    ls_anim_presented();
    ls_anim_presented();
    LS_EQ_INT(sweep_column(area), at2);
    ls_anim_cancel();
    ls_tui_end();
}

/* A real frame sequence of an opening, through the router and the raster, at
   the frame spacing a P25 decode actually leaves for the UI. Every file is one
   presented frame, so flicking through them is the animation as the panel
   would show it. */
LS_CASE(the_opening_renders_a_frame_sequence_at_p25_frame_spacing)
{
    register_once();
    int saved_font = ls_tui_font_index();
    ls_tui_set_font_index(0);
    LS_CHECK(ls_tui_begin(568, 1232));
    ls_tui_status_set_clock("12:34Z");
    ls_tui_set_theme(&ls_theme_terminal_bay);
    ls_shim_time_live(0);
    ls_shim_time_set(1000000);
    ls_tui_screen_show(1);
    frame(1);
    ls_anim_start(LS_ICON_WAVE, ls_tui_screen_name(1), TUI_CYAN);
    int shown = 0;
    while (ls_anim_active() && shown < 16) {
        frame(1);
        char name[32];
        snprintf(name, sizeof(name), "opening-%02d", shown++);
        sensor_pixels(name, false);
        ls_shim_time_advance(65000);   /* P25 under load */
    }
    LS_EQ_INT(shown, 4); /* 0, 65, 130, 195 ms; body due at 260 ms */
    LS_CHECK(!ls_anim_active());
    ls_tui_status_set_clock("");
    ls_tui_end();
    ls_tui_set_font_index(saved_font);
}

/* Bounded under a stall, and cancellable at any point. */
LS_CASE(the_opening_is_bounded_and_always_interruptible)
{
    register_once();
    LS_CHECK(ls_tui_begin(568, 1232));
    const tui_rect area = tui_rect_make(0, 2, 40, 50);
    ls_shim_time_live(0);

    /* A frame that never comes: the opening is overdue and does not replay. */
    ls_shim_time_set(2000000);
    ls_anim_start(LS_ICON_WAVE, "P25", TUI_CYAN);
    ls_shim_time_advance(500000);
    LS_CHECK(!ls_anim_active());
    LS_CHECK(!draw_opening(area));

    /* A UI that goes away mid-opening drops the rest rather than catching up. */
    ls_shim_time_set(3000000);
    ls_anim_start(LS_ICON_WAVE, "P25", TUI_CYAN);
    LS_CHECK(present_frame(area) >= -1);
    ls_shim_time_advance(400000);
    LS_CHECK(!ls_anim_active());
    LS_CHECK(!draw_opening(area));

    /* Slow frames do not extend the deadline to finish decoration. */
    const int slow[] = {250000, 67000};
    for (unsigned k = 0; k < sizeof(slow) / sizeof(slow[0]); ++k) {
        ls_shim_time_set(4000000);
        ls_anim_start(LS_ICON_PLANE, "P25", TUI_CYAN);
        int frames = 0;
        for (;;) {
            const int col = present_frame(area);
            if (col == -2) break;
            ls_shim_time_advance(slow[k]);
            LS_CHECK(++frames <= 40);
        }
        LS_CHECK(!ls_anim_active());
        LS_CHECK_MSG(esp_timer_get_time() - 4000000 <= 250000 + slow[k],
                     "the capped opening ran for %lld us at %d us a frame",
                     (long long)(esp_timer_get_time() - 4000000), slow[k]);
        LS_CHECK(frames <= 4);
    }

    /* A key press stops it immediately, from any phase. */
    ls_shim_time_set(6000000);
    ls_anim_start(LS_ICON_WAVE, "FM", TUI_CYAN);
    LS_CHECK(present_frame(area) >= -1);
    ls_shim_time_advance(30000);
    LS_CHECK(present_frame(area) >= -1);
    LS_CHECK(ls_anim_active());
    ls_anim_cancel();
    LS_CHECK(!ls_anim_active());
    LS_CHECK(!draw_opening(area));
    ls_tui_end();
}
