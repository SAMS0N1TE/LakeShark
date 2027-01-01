/* LS_TEST_SOURCES: the three screens plus tui_core, with the state they read faked */

#include "ls_pager_log.h"
#include "ls_test.h"
#include "../fixtures/gain.h"
#include "rec_scope.h"
void ls_shim_keypad(int present);
#include "ls_value.h"
#include "ls_map.h"
#include "ls_rec_replay.h"
#include <math.h>
#include <stdlib.h>
#include "rec_watch.h"
#include "tui_core.h"
#include "ls_tui_screen.h"
#include "ls_keyboard.h"
#include "ls_app.h"
#include "ls_app_docs.h"
#include "ls_anim.h"
#include "ls_icons.h"
/* ls_tile_grid and ls_tile_shape: the layout under test. */
#include "ls_tui_ui.h"
#include "ls_rf_panel.h"
#include "ls_notify.h"
#include "ls_deskui.h"
#include "ls_radio_panel.h"
#include "ls_numpad.h"
#include "ls_theme.h"
#include "apps/rec/rec_state.h"
#include "apps/p25/p25_health.h"
#include "p25_state.h"
p25_state_t P25;
uint32_t s_tune_freq_hz = 851012500;
#include "radio/radio_health.h"
#include "radio/receiver_diagnostics.h"
#include "apps/fm/fm_state.h"
#include "apps/fm/fm_hf.h"
#include "apps/acars/acars_app.h"
#include "apps/fm/fm_mode_label.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/same_store.h"
#include <dirent.h>
#include "screens/main/fm_aprs_view.h"
#include "ls_action.h"
#include "ls_follow.h"
#include "apps/adsb/adsb_app.h"
#include "apps/adsb/adsb_state.h"
#include "esp_timer.h"
#include "ls_gps.h"
#include "ls_mesh.h"
#include "ls_lora.h"
bool ls_radios_who(const char *owner, const char **app) { (void)owner; (void)app; return false; }   /* SETTINGS > RADIO */
bool ls_radios_stop(const char *owner, const char **app) { (void)owner; (void)app; return false; }  /* DRONES */
bool ls_scr_files_show_path(const char *path, void (*done)(void)) { (void)path; (void)done; return true; }   /* LOCKER */
bool ls_lora_rx_no_crc(void) { return false; }   /* LORA LABS */
#include "ls_gauge.h"
#include "ls_errlog.h"
#include "ls_sdcard.h"
#include "freertos/task.h"
#include "ls_imu.h"
#include "ls_field.h"
#include "ls_waterfall.h"
#include "ls_wf_source.h"
#include "ls_sigid_live.h"
#include "ls_skyview.h"
#include "ls_picker.h"
#include "ls_options.h"
#include "ls_scan_options.h"
/* The scanner panel, up here because cases either side of the file press its
   controls through ls_radio_panel_control_rect. */
#include "ls_radio_panel.h"
#include "ls_radio_select.h"
#include "scan_engine.h"

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include "core/ls_tz.h"
#ifdef _WIN32
#include <io.h>
#include <share.h>
#include <fcntl.h>
#endif
#include <time.h>
#include <ctype.h>
#include <stdio.h>

/* The board ls_radio_select sees (bench/tools/lssim_rsel.c). */
void lssim_rsel_board(const ls_rsel_hw_t *hw);
void lssim_rsel_clear_choices(void);
/* Every radio fitted, so the RADIO lists refuse nothing for want of one. */
static void board_full(void)
{
    ls_rsel_hw_t hw;
    memset(&hw, 0, sizeof(hw));
    for (int i = 0; i < LS_RSEL_RADIOS; i++) hw.present[i] = true;
    hw.lora_caps = LS_LORA_CAP_LORA | LS_LORA_CAP_FSK;
    hw.lora_name = "SX126x";
    lssim_rsel_board(&hw);
}
/* Back to the usual bench, with nothing chosen. */
static void board_usual(void)
{
    lssim_rsel_board(NULL);
    lssim_rsel_clear_choices();
}
/* Move a picker's cursor to a row, from the top. */
static void picker_row(int row)
{
    for (int i = 0; i < 20; i++) ls_picker_key(LS_TK_UP, 0);
    for (int i = 0; i < row; i++) ls_picker_key(LS_TK_DOWN, 0);
}

/* Move it to the row called `name`, as it is typed: a sheet orders its rows
   by what they do. */
static void picker_find(const char *name)
{
    while (ls_picker_filtered()) ls_picker_key(LS_TK_BACKSPACE, 0);
    for (; *name; name++) ls_picker_key(LS_TK_CHAR, *name);
}
/* A row of three or more choices opens them; take number `n`. */
static bool find_text(const char *text, int *col, int *row);
static bool find_text_below(const char *over, const char *text, int *col, int *row);
static void picker_choose(const char *name, int n)
{
    picker_find(name);
    ls_picker_key(LS_TK_ENTER, 0);
    picker_row(n);
    ls_picker_key(LS_TK_ENTER, 0);
}

/* Move it to a radio's row. A dongle that was never plugged in has no row,
   so a radio's row is its number less the ones before it that are left out. */
static void picker_radio(int radio)
{
    ls_rsel_hw_t hw;
    ls_rsel_hw(&hw);
    int row = radio;
    for (int r = 0; r < radio; r++) {
        if (r == LS_RSEL_SDR_RTL || r == LS_RSEL_SDR_HACKRF) {
            if (!hw.present[r] && !hw.sdr_seen[r == LS_RSEL_SDR_HACKRF]) row--;
        } else if (r == LS_RSEL_CC1101 || r == LS_RSEL_NRF24 || r == LS_RSEL_NFC) {
            if (!hw.present[r] && !hw.mixrf_seen) row--;
        }
    }
    picker_row(row);
}

/* ---------------------------------------------------------------- fakes -- */
bool ls_mesh_peer_at(int rank, ls_mesh_peer_t *out)
{ (void)rank; (void)out; return false; }

/* Values chosen so every conditional branch in the screens is on: counters
   non-zero so they take the red path, a fix present, a ring nearly full. */
static int s_bright = 60, s_vol = 40, s_dimt = 60, s_boot = 1;
static bool s_autodim = true, s_usb = false;

int  settings_get_brightness(void) { return s_bright; }
void settings_set_brightness(int v) { s_bright = v; }
bool settings_get_autodim(void) { return s_autodim; }
void settings_set_autodim(bool v) { s_autodim = v; }
int  settings_get_autodim_timeout(void) { return s_dimt; }
void settings_set_autodim_timeout(int v) { s_dimt = v; }
/* SET goes through display_ctl now; on the bench it is the same fake. */
int  display_ctl_get_user(void) { return s_bright; }
/* What a slider drag reaches: the panel moves at once (preview) and the
   level is stored once, by the set, when the finger lifts. Counted, so a
   drag is seen to save once rather than once a frame. */
static int s_bright_sets, s_bright_previews;
void display_ctl_set_user(int v) { s_bright = v; s_bright_sets++; }
void display_ctl_preview_user(int v) { s_bright = v; s_bright_previews++; }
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

/* ADSB's radar page () reads a centre point through these two -
   the saved home here, a live fix through ls_gps_get() below. Faked rather
   than linked for the same reason the rest of settings is: both settings.c
   and ls_gps.c reach into NVS and a UART driver that do not exist on the
   host. No fix by default, so the radar's own "no position" branch is what
   a test that does not seed one exercises - the same reasoning seed_adsb()
   gives for aircraft. */
bool settings_get_home(float *lat, float *lon)
{
    if (lat) *lat = 28.54f;
    if (lon) *lon = -81.3800f;
    return true;
}

/* Geographic rendering has its own real-reader/renderer host suite.
 * This screen fixture supplies a deterministic basemap projection only. */
static int map_zoom=8;
int ls_map_zoom(void) {return map_zoom;}
void ls_map_zoom_by(int dz) {map_zoom+=dz;if(map_zoom<0)map_zoom=0;if(map_zoom>22)map_zoom=22;}
void ls_map_zoom_limits(int *lo,int *hi) {if(lo)*lo=0;if(hi)*hi=22;}
int ls_map_tile_px(void) {return 76;}
void ls_map_preview_frame(tui_rect a,int *pw,int *ph,int *tp) {if(pw)*pw=a.w*3;if(ph)*ph=a.h*5;if(tp)*tp=76;}
bool ls_map_cartocore_style(void) {return false;}
bool ls_map_render_busy(void) {return false;}
const char *ls_map_status(void) {return NULL;}
void ls_map_preview_leave(void) {}
void ls_map_follow_set(bool enable) {(void)enable;}
void ls_map_preview_reserve(tui_rect a,int x,int y,int w) {(void)a;(void)x;(void)y;(void)w;}
void ls_map_preview_labels(tui_surface *sf,tui_rect a) {(void)sf;(void)a;}
void ls_map_get_center(double *lat,double *lon) {if(lat)*lat=28.54;if(lon)*lon=-81.38;}
void ls_map_pan(double dx,double dy) {(void)dx;(void)dy;}
const uint16_t *ls_map_render(int *w,int *h) {if(w)*w=0;if(h)*h=0;return NULL;}
void ls_map_preview(tui_surface *sf,tui_rect a,double lat,double lon)
{(void)sf;(void)a;(void)lat;(void)lon;}
bool ls_map_preview_point(double lat,double lon,tui_rect a,int *x,int *y)
{
    *x=a.x+a.w/2+(int)lround((lon+81.38)*20);
    *y=a.y+a.h/2-(int)lround((lat-28.54)*20);
    return *x>=a.x && *x<a.x+a.w && *y>=a.y && *y<a.y+a.h;
}
/* The aircraft layer, reduced to one mark per contact on the same
   projection, so the radar's hit-testing is exercised. */
bool (*ls_map_preview_shows)(int slot, int64_t now_us);
int ls_map_preview_air(tui_surface *sf,tui_rect a,ls_map_plot_t *plots,int max)
{
    int n=0;
    struct {int x0,x1,y;} taken[ADSB_MAX_TRACKED*2]; int nt=0;
    for(int i=0;i<ADSB_MAX_TRACKED && n<max;i++) {
        const adsb_aircraft_t *ac=adsb_state_get(i);
        int x,y;
        if(!ac || !ac->active || !ac->pos_valid || !ls_map_preview_point(ac->lat,ac->lon,a,&x,&y)) continue;
        tui_put_char(sf,a,x,y,'>',TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        plots[n++]=(ls_map_plot_t){x,y,ac->icao};
        /* A label one cell right of its mark, skipped rather than drawn
           over one already there - the rule the map's layer keeps. */
        const int len=(int)strlen(ac->callsign), x0=x+1, x1=x+len;
        bool clear=len>0;
        for(int k=0;k<nt && clear;k++) if(taken[k].y==y && x0<=taken[k].x1+1 && x1>=taken[k].x0-1) clear=false;
        if(clear) { tui_put_str(sf,a,x0,y,ac->callsign,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)); taken[nt].x0=x0; taken[nt].x1=x1; taken[nt++].y=y; }
    }
    return n;
}

static bool s_gps_fix = false;
static bool s_gps_sat_view;
static double s_gps_lat = 28.6955, s_gps_lon = -81.0930;
void ls_gps_get(ls_gps_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->fix = s_gps_fix;
    if(s_gps_sat_view) { out->last_sentence_us=out->last_gsv_us=esp_timer_get_time(); out->sat_count=2; out->sats_visible=2; out->sats[1].prn=9; out->sats[0].prn=7; out->sats[0].snr=38; out->sats[0].azimuth=90; out->sats[0].elevation=45; }
    out->lat_deg = s_gps_lat;
    out->lon_deg = s_gps_lon;
}
/* DIAG lists the radios and sensors now, so this fixture has to
   answer for them. Everything reports ABSENT, which is the honest state of a
   host with no board attached and - more usefully - is the branch every
   other LakeShark variant renders. The screen's "not fitted" path is the one
   a test can actually check here; the fitted one belongs to lssim, which
   fakes a T-Display-P4. */
static bool s_lora_fitted, s_lora_fg, s_lora_bg;
static ls_mesh_stats_t s_mesh_stats;
bool ls_lora_present(void) { return s_lora_fitted; }
ls_lora_chip_t ls_lora_fitted(void) { return s_lora_fitted ? LS_LORA_CHIP_LR20XX : LS_LORA_CHIP_NONE; }
#include "ls_lora_lr20xx.h"

uint32_t s_tune_freq_hz;   /* where P25 is tuned; its voice log asks */
bool lr20xx_chip_health(lr20xx_health_t *out) { (void)out; return false; }
bool ls_mesh_radio_wanted(void) { return s_lora_fg; }
bool ls_mesh_radio_bg(void) { return s_lora_bg; }
bool ls_gps_running(void) { return false; }
/* The IMU is the one part here that is switchable, because the
   health page's sensor detail has two branches worth rendering and they are
   different pages: the axes, and the sentence that says there are none.

   Absent by DEFAULT, like everything else in this block - that is the honest
   state of a host with no board, and it is the branch every other LakeShark
   variant renders. A case that wants the axes says so and puts it back. */
static bool            s_imu_fitted;
static bool            s_imu_read_ok = true;
static ls_imu_sample_t s_imu_fake;

bool ls_imu_present(void) { return s_imu_fitted; }
ls_imu_pose_t ls_imu_pose(void) { return LS_IMU_FLAT; }

bool ls_imu_read(ls_imu_sample_t *out)
{
    if (!s_imu_fitted || !s_imu_read_ok || !out) return false;
    *out = s_imu_fake;
    return true;
}

float ls_imu_heading(void) { return 119.0f; }

static void imu_fitted(bool on)
{
    s_imu_fitted = on;
    memset(&s_imu_fake, 0, sizeof(s_imu_fake));
    if (!on) return;
    s_imu_fake.ax = -0.98f; s_imu_fake.ay = 0.04f; s_imu_fake.az = -0.06f;
    s_imu_fake.gx = 0.3f;   s_imu_fake.gy = -0.2f; s_imu_fake.gz = 0.1f;
    s_imu_fake.mx = 18.0f;  s_imu_fake.my = -31.0f; s_imu_fake.mz = -44.0f;
    s_imu_fake.mag_valid = true;
    s_imu_fake.temp_c = 34.5f;
}
/* And the mesh counters on the same page. Zeros, which is what a
   radio that is not fitted has done. */
void ls_mesh_get_stats(ls_mesh_stats_t *o) { if (o) *o = s_mesh_stats; }
/* ls_gauge_get is in bench/shims/tui_hw_stubs.c, which every one of
   these links - and it already answers "no gauge", which is the branch
   worth rendering. */
bool ls_mesh_listen_only(void) { return false; }
bool ls_mesh_running(void) { return false; }

/* What SET stored, so a case can check that a press persisted what
   it showed and not only what it drew. */
static int  s_theme_stored = -1;
static bool s_daylight_stored;
int  settings_get_theme(void) { return s_theme_stored < 0 ? 0 : s_theme_stored; }
void settings_set_theme(int v) { s_theme_stored = v; }
bool settings_get_daylight(void) { return s_daylight_stored; }
void settings_set_daylight(bool v) { s_daylight_stored = v; }

static const ls_tui_theme_t *s_active;

const ls_tui_theme_t *ls_tui_get_theme(void)
{
    return s_active ? s_active : ls_tui_theme_at(0);
}
void ls_tui_set_theme(const ls_tui_theme_t *t) { s_active = t; }

/* Daylight's flag lives beside that pointer, so it is faked beside
   it. Which palette that means is ls_theme.c's rule, linked for real. */
static bool s_daylight;
void ls_tui_set_daylight(bool on) { s_daylight = on; }
bool ls_tui_daylight(void) { return s_daylight; }
const ls_tui_theme_t *ls_tui_active_theme(void)
{
    return ls_tui_theme_effective(ls_tui_get_theme(), s_daylight);
}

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
static bool s_rec_autosave_on = true, s_rec_save_busy;
bool rec_get_autosave(void) { return s_rec_autosave_on; }
bool rec_save_busy(void) { return s_rec_save_busy; }
uint64_t rec_dir_free_bytes(void) { return 1500ull * 1024 * 1024; }
static const char *s_rec_dir = "/sdcard/rec";
const char *rec_dir(void) { return s_rec_dir; }
bool rec_active(void) { return s_rec_armed; }
void rec_arm(void) { s_rec_armed = true; }
void rec_arm_request(void) { s_rec_armed = true; }
void rec_disarm(void) { s_rec_armed = false; }
void rec_disarm_only(void) { s_rec_armed = false; }

/* FM's state is one global struct. adsb_state.c is linked for real, since it
   needs nothing but esp_timer, and is seeded with actual aircraft through its
   own creation path - a list screen tested against an empty list is a list
   screen tested against its early return. */
static float s_scan_db[FM_SCAN_BINS_MAX];
fm_state_t FM = { .scan_db = s_scan_db };
bool ls_wf_owns_iq(void) { return false; }
void p25_request_gain(int v) { P25.rtl_gain_tenths = v; }
static int s_fm_gain_saves;
static float s_fm_gain_saved;
void lakeshark_fm_set_gain(int v)
{
    FM.gain_tenths = v;
    s_fm_gain_saved = v * 0.1f;
    s_fm_gain_saves++;
}
void lakeshark_p25_set_gain(int v) { P25.rtl_gain_tenths = v; }
static bool s_fm_frequency_locked;
static uint32_t s_fm_frequency_lock_hz;
void lakeshark_fm_frequency_lock(bool on)
{
    s_fm_frequency_locked=on;
    s_fm_frequency_lock_hz=on?FM.freq_hz:0;
}
bool lakeshark_fm_frequency_locked(void){return s_fm_frequency_locked;}
bool lakeshark_fm_set_freq(uint32_t hz)
{
    if (s_fm_frequency_locked && hz != s_fm_frequency_lock_hz) return false;
    FM.freq_hz = hz; return true;
}
void lakeshark_fm_set_baud(int baud){if(baud==0)FM.pocsag_auto=true;else{FM.pocsag_auto=false;FM.pocsag_baud=baud;}}
uint32_t lakeshark_fm_frequency_lock_hz(void){return s_fm_frequency_lock_hz;}
int lakeshark_fm_squelch_get(void){return FM.squelch_tenths;}
extern int ls_test_wf_pumps, ls_test_wf_releases;
const char *ls_wf_source_label(ls_wf_src_t src) { static const char *names[]={"AUTO","P25","FM","LORA"}; return names[src]; }
const char *ls_wf_source_blocked(ls_wf_src_t src) { (void)src; return NULL; }
bool ls_wf_source_set_view(ls_wf_src_t src, ls_wf_view_t view, uint32_t lo, uint32_t hi, const char **why)
{ (void)src; (void)view; (void)lo; (void)hi; (void)why; return false; }
void ls_wf_source_get_view(ls_wf_src_t src, ls_wf_view_t *view, uint32_t *lo, uint32_t *hi)
{ (void)src; if (view) *view = LS_WF_VIEW_LIVE; if (lo) *lo = 0; if (hi) *hi = 0; }
void ls_wf_source_remembered(ls_wf_src_t src, ls_wf_view_t view, uint32_t *lo, uint32_t *hi)
{ (void)src; (void)view; if (lo) *lo = 0; if (hi) *hi = 0; }
int ls_wf_source_live_spans(ls_wf_src_t src, uint32_t *hz, int max) { (void)src; (void)hz; (void)max; return 0; }
int ls_wf_source_limits(ls_wf_src_t src, uint32_t (*lohi)[2], int max) { (void)src; (void)lohi; (void)max; return 0; }
void ls_wf_source_listen(void) { }
void ls_wf_source_c6_register(const ls_wf_c6_ops_t *ops) { (void)ops; }
bool ls_wf_source_w16(void) { return false; }
void ls_wf_source_sdr(ls_rsel_radio_t radio) { (void)radio; }
bool ls_wf_source_wide_sdr(void) { return false; }
bool ls_wf_source_sdr_lent(void) { return false; }
bool ls_rfs_borrow_dfs(unsigned who, bool take) { (void)who; (void)take; return true; }
const char *ls_wf_source_progress(void) { return NULL; }
ls_wf_idle_t ls_wf_source_idle(void) { return LS_WF_IDLE_WAITING; }
const char *ls_wf_source_idle_reason(void) { return "Waiting for the first spectrum row"; }
const char *ls_wf_preset_none(ls_wf_src_t src) { (void)src; return NULL; }
void ls_wf_fm_sweep(bool on){FM.mode=on?FM_MODE_SCAN:FM_MODE_LISTEN;}
int ls_wf_preset_count(ls_wf_src_t src){return src==LS_WF_SRC_FM?1:0;}
const char *ls_wf_preset_label(ls_wf_src_t src,int i)
{return src==LS_WF_SRC_FM&&i==0?"VHF land":"";}
const char *ls_wf_preset_detail(ls_wf_src_t src,int i)
{return src==LS_WF_SRC_FM&&i==0?"150-162":"";}
const char *ls_wf_preset_current(ls_wf_src_t src)
{return src==LS_WF_SRC_FM?"VHF land":"-";}
bool ls_wf_preset_apply(ls_wf_src_t src,int i)
{return src==LS_WF_SRC_FM&&i==0;}

/* The live master volume, which audio_volume_set() moves and a setting
   screen has to reach; settings_set_volume() only stores it for next boot. */
static int s_audio_vol = 60;
static int s_audio_vol_calls;
int audio_volume_get(void) { return s_audio_vol; }
static bool s_audio_muted;
bool audio_is_muted(void) { return s_audio_muted; }
void audio_toggle_mute(void) { s_audio_muted = !s_audio_muted; }
void audio_mute_set(bool muted) { s_audio_muted = muted; }
void audio_volume_set(int v)
{
    s_audio_vol_calls++;
    s_audio_vol = v < 0 ? 0 : v > 100 ? 100 : v;
    settings_set_volume(s_audio_vol);
}
/* A dragging finger's volume: heard, never stored. */
static int s_audio_previews;
void audio_volume_preview(int v)
{
    s_audio_previews++;
    s_audio_vol = v < 0 ? 0 : v > 100 ? 100 : v;
}
/* FM's gain under a dragging finger: the receiver moves, nothing is saved
   (the board's lakeshark_fm_set_gain_live). */
static int s_fm_gain_live_calls;
void lakeshark_fm_set_gain_live(int tenths) { s_fm_gain_live_calls++; FM.gain_tenths = tenths; }

static bool s_adsb_rising_history;
const uint16_t *perf_history_good(void);
const uint16_t *perf_history_bursts(void) { return perf_history_good(); }
const uint16_t *perf_history_good(void)
{

    static uint16_t h[64];
    for (int i = 0; i < 64; i++) h[i] = (uint16_t)(s_adsb_rising_history ? i :
        i < 32 ? i * 8 : (63 - i) * 8);
    return h;
}

static void seed_fm(void)
{
    memset(&FM, 0, sizeof(FM)); FM.scan_db = s_scan_db;
    FM.freq_hz = 162550000u;
    FM.gain_tenths = 280;
    FM.squelch_tenths = 120;
    FM.squelch_open = true;
    FM.iq_level = 0.42f;
    FM.iq_bytes_sec = 240000;
    FM.pocsag_sync = true;
    FM.pocsag_pages = 12;
    FM.scan_bins = 128;
    FM.scan_sweeps = 4;
    FM.scan_peak_hz = 162400000u;
    /* A fraction of FM_SCAN_FLOOR_DB..FM_SCAN_TOP_DB, which is what
       the sweep writes. This filled it with -90..-51, the same mistaken dBFS
       reading the waterfall's pump made. */
    for (int i = 0; i < 128 && i < FM_SCAN_BINS_MAX; i++)
        FM.scan_db[i] = 0.05f + 0.02f * (float)(i % 40);

    FM.page_count = FM_PAGE_LOG_MAX;
    FM.page_head = 3;
    for (int i = 0; i < FM_PAGE_LOG_MAX; i++) {
        FM.pages[i].protocol = (i & 1) ? FM_PAGE_PROTOCOL_FLEX
                                       : FM_PAGE_PROTOCOL_POCSAG;
        snprintf(FM.pages[i].text, sizeof(FM.pages[i].text),
                 "page %d with text long enough to need truncating somewhere", i);
    }
}

static void seed_adsb(void)
{
    adsb_state_init();
    for (uint32_t i = 0; i < 6; i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(0xA00000u + i);
        if (!a) continue;
        a->good_msg_count = 40 + (int)i;
        a->crc_err_count = (int)i;
        a->pending_alt = 30000 + (int)i * 500;
        a->pending_vel = 420;
        a->pending_hdg = 90;
        for (int k = 0; k < 32; k++)
            a->alt_history[k] = (int16_t)(300 + k);
    }
}

void perf_init(void) { }
int perf_get_bursts_per_sec(void) { return 60; }

uint32_t perf_get_crc_good(void)     { return 48213; }
uint32_t perf_get_crc_err(void)      { return 91; }
uint32_t perf_get_msgs_per_sec(void) { return 37; }

void ls_tui_touch_stats(uint32_t *reads, uint32_t *taps, int *col, int *row)
{
    if (reads) *reads = 4210;
    if (taps) *taps = 17;
    if (col) *col = 12;
    if (row) *row = 5;
}

void ls_tui_last_cost(uint32_t *us, int *cells)
{
    if (us) *us = 1234;
    if (cells) *cells = 62;
}

/* ------------------------------------------------------------- fixtures -- */

#define W 130
#define H 92
#define SENTINEL '#'

static tui_cell g_back[W * H];
static tui_cell g_front[W * H];
static tui_surface g_sf;

static void fresh(void)
{
    tui_surface_setup(&g_sf, g_back, g_front, W, H);
    for (int i = 0; i < W * H; i++) {
        g_back[i].ch = SENTINEL;
        g_back[i].attr = TUI_DEFAULT_ATTR;
    }
}

static int escaped(tui_rect r)
{
    int n = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            if (tui_rect_contains(r, x, y)) continue;
            if (g_back[y * W + x].ch != SENTINEL) n++;
        }
    return n;
}

/* GPS screen is outside this pane fixture; the simulator links the real screen. */
static int rec_gps_draws, rec_gps_keys;
static void rec_gps_draw(tui_surface *sf,tui_rect a) {(void)sf;(void)a;rec_gps_draws++;}
static bool rec_gps_key(ls_tk_t k,char c) {(void)k;if(c=='r')rec_gps_keys++;return true;}
static bool rec_gps_touch(int x,int y) {(void)x;(void)y;return true;}
const ls_tui_screen_t ls_scr_gps = { .name = "GPS", .draw=rec_gps_draw, .key=rec_gps_key, .touch=rec_gps_touch };

extern const ls_tui_screen_t ls_scr_falls, ls_scr_settings, ls_scr_diag, ls_scr_rec,
                             ls_scr_home, ls_scr_fm, ls_scr_adsb, ls_scr_labs, ls_scr_journal, ls_scr_subghz, ls_scr_mixrf,
                             ls_scr_notes, ls_scr_compass, ls_scr_experiments, ls_scr_terminal,
                             ls_scr_update, ls_scr_lorasniff, ls_scr_zigbee, ls_scr_dect;

static const ls_tui_screen_t *const SCREENS[] = {
    &ls_scr_settings, &ls_scr_diag, &ls_scr_rec, &ls_scr_home,
    &ls_scr_fm, &ls_scr_adsb, &ls_scr_labs, &ls_scr_journal, &ls_scr_subghz, &ls_scr_mixrf,
    &ls_scr_notes, &ls_scr_compass, &ls_scr_experiments, &ls_scr_terminal,
    &ls_scr_update, &ls_scr_lorasniff, &ls_scr_zigbee, &ls_scr_dect,
};

extern bool lssim_rsel_m5;
/* No LR2021 I/Q here to look at closer. */
bool lr_spec_zoom(unsigned factor, uint32_t view_hz) { (void)factor; (void)view_hz; return false; }
unsigned lr_spec_zoom_factor(void) { return 1; }
bool ls_wf_source_zoom(ls_wf_owner_t owner, unsigned factor, uint32_t hz) { (void)owner; (void)factor; (void)hz; return false; }

LS_CASE(terminal_down_preserves_live_draft_and_history_restores_it)
{
    ls_scr_terminal.enter();
    ls_scr_terminal.key(LS_TK_ESC, 0);
    const char *cmd = "heap";
    for (const char *p = cmd; *p; p++) ls_scr_terminal.key(LS_TK_CHAR, *p);
    ls_scr_terminal.key(LS_TK_ENTER, 0);
    const char *draft = "date";
    for (const char *p = draft; *p; p++) ls_scr_terminal.key(LS_TK_CHAR, *p);
    ls_scr_terminal.key(LS_TK_DOWN, 0);
    ls_scr_terminal.key(LS_TK_UP, 0);
    ls_scr_terminal.key(LS_TK_DOWN, 0);
    ls_scr_terminal.key(LS_TK_DOWN, 0);
    ls_scr_terminal.key(LS_TK_CHAR, 'X');
    /* Opening KEYS exposes the actual unsent input without running it. */
    fresh();
    ls_scr_terminal.draw(&g_sf, tui_rect_make(0, 0, W, H));
    int x = -1, y = -1;
    for (int row = 0; row < H; row++)
        for (int col = 0; col + 4 < W; col++)
            if (g_back[row * W + col].ch == 'd' &&
                g_back[row * W + col + 1].ch == 'a' &&
                g_back[row * W + col + 2].ch == 't' &&
                g_back[row * W + col + 3].ch == 'e' &&
                g_back[row * W + col + 4].ch == 'X') { x = col; y = row; }
    LS_CHECK(x >= 0);
    if (x >= 0) ls_scr_terminal.touch(x, y);
    LS_EQ_STR(ls_keyboard_text(), "dateX");
    ls_keyboard_close();
    ls_scr_terminal.key(LS_TK_ESC, 0);
    ls_scr_terminal.leave();
}
#define N_SCREENS ((int)(sizeof(SCREENS) / sizeof(SCREENS[0])))

/* ------------------------------------------------------------ the grid -- */

static int s_grid_cols = 115, s_grid_rows = 27;

/* The image-cell stubs stay inert by default. The zoom regression enables
   this small capture so it can inspect the shared pixel renderer's output. */
static bool s_fake_images;
static tui_rect s_fake_image_cells;
static const uint16_t *s_fake_image_src;
static int s_fake_image_w, s_fake_image_h;
static uint32_t s_fake_image_serial;
bool ls_tui_has_images(void) { return s_fake_images; }
void ls_slide_want(int side) { (void)side; }          /* the slide sheets, not linked here */
void ls_tui_image(tui_rect cells, const uint16_t *src, int w, int h, uint32_t serial)
{ s_fake_image_cells=cells; s_fake_image_src=src; s_fake_image_w=w; s_fake_image_h=h; s_fake_image_serial=serial; }
bool ls_tui_image_now(tui_rect *cells, const uint16_t **src, int *w, int *h, uint32_t *serial)
{
    if (!s_fake_images || !s_fake_image_src) return false;
    if (cells) *cells=s_fake_image_cells; if (src) *src=s_fake_image_src;
    if (w) *w=s_fake_image_w; if (h) *h=s_fake_image_h;
    if (serial) *serial=s_fake_image_serial;
    return true;
}
void ls_tui_image_ring(tui_rect cells, const uint16_t *src, int w, int h,
                       int x0, int y0, int dx, int dy, uint32_t serial)
{ (void)x0; (void)y0; (void)dx; (void)dy; ls_tui_image(cells,src,w,h,serial); }
ls_tui_plot_t *ls_tui_plot(tui_rect cells, int w, int h) { (void)cells; (void)w; (void)h; return NULL; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = s_grid_cols;
    if (rows) *rows = s_grid_rows;
    if (cw)   *cw = 10;
    if (ch)   *ch = 17;
}

int ls_tui_turned(int *w, int *h)
{
    if (w) *w = s_grid_cols * 10;
    if (h) *h = s_grid_rows * 17;
    return s_grid_cols > s_grid_rows ? 1 : 0;
}
void ls_tui_inset(int *ox, int *oy)
{
    if (ox) *ox = 0;
    if (oy) *oy = 0;
}
/* Each draw targets the fixture's cell buffer directly. */
bool ls_tui_tray_freeze(tui_surface *sf, tui_rect area, const void *owner, bool moving)
{
    (void)sf; (void)area; (void)owner; (void)moving;
    return false;
}
void ls_tui_tray_save(void) {}
void ls_tui_tray_note(uint32_t draw_us) { (void)draw_us; }

void ls_tui_invalidate(void) { }
/* The corner padding the real ls_tui.c works out from the panel's
   pixels. These panes have square corners, so there is nothing to stand off. */
int ls_tui_corner_pad(int row) { (void)row; return 0; }
bool ls_tui_cutout(tui_rect *cells) { if (cells) *cells = tui_rect_make(0, 0, 0, 0); return false; }

static void grid_for(tui_rect pane)
{
    const bool wide = pane.w > pane.h;
    s_grid_cols = wide ? 115 : 48;
    s_grid_rows = wide ? 27 : 66;
}

static const tui_rect PANES[] = {
    {  1,  2, 113, 24 },   /* landscape body            */
    {  1,  2,  46, 63 },   /* portrait body             */
    {  1,  2,  46, 30 },   /* portrait, split in half   */
    {  1,  2,  56, 24 },   /* landscape, split in half  */
    {  1,  2,  20,  6 },   /* far smaller than intended */
    {  1,  2,  10,  3 },   /* absurd                    */
    {  1,  2,   4,  2 },   /* degenerate but positive   */
};

extern void ls_scr_fm_show_page(int page);

static ls_act_status_t fm_test_select(const ls_args_t *args, ls_val_t *out)
{
    (void)out;
    fm_mode_t mode;
    if (!args || args->n != 1 || !fm_mode_parse(args->v[0].s, &mode))
        return LS_ACT_BADARG;
    FM.mode = mode;
    return LS_ACT_OK;
}

static float s_sql_seen;
static int   s_sql_calls;
/* The STEP control reads its current value before it writes the next one, and
   ls_value_builtin is not linked here, so the value has to be published too or
   the step reports UNAVAILABLE and never reaches the action. */
static bool fm_test_sql_value(ls_val_t *out)
{
    out->kind = LS_VAL_FLOAT;
    out->f = (float)FM.squelch_tenths;
    return true;
}
static ls_act_status_t fm_test_sql(const ls_args_t *args, ls_val_t *out)
{
    (void)out;
    if (!args || args->n != 1) return LS_ACT_BADARG;
    s_sql_seen = args->v[0].kind == LS_VAL_INT ? (float)args->v[0].i
                                               : args->v[0].f;
    s_sql_calls++;
    return LS_ACT_OK;
}

LS_CASE(squelch_down_lowers_squelch_instead_of_toggling_the_sweep)
{
    /* The screen's own key() claims some letters and returns before the quick
       bar is ever consulted, so a quick control that names one of those is a
       control with no key at all. SQUELCH named 'w', RUN SWEEP already had it,
       and winding the squelch down toggled the sweep and dropped the receiver
       back into whatever sub-mode it came from. */
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    ls_action_register("fm.sql", "f", LS_CAP_TUNE, fm_test_sql, "squelch");
    ls_value_publish("fm.sql", "%", fm_test_sql_value);
    s_sql_calls = 0; s_sql_seen = -1.0f;
    FM.mode = FM_MODE_LISTEN;
    FM.squelch_tenths = 40;

    ls_scr_fm.enter();
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'm'));          /* into the detail page */

    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'a'));          /* squelch down */
    LS_EQ_INT(1, s_sql_calls);
    LS_CHECK_MSG(s_sql_seen < 40.0f,
                 "squelch down asked for %.1f against a starting 40",
                 (double)s_sql_seen);
    LS_EQ_INT(FM_MODE_LISTEN, (int)FM.mode);

    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 's'));          /* squelch up */
    LS_EQ_INT(2, s_sql_calls);
    LS_CHECK_MSG(s_sql_seen > 40.0f,
                 "squelch up asked for %.1f against a starting 40",
                 (double)s_sql_seen);
    LS_EQ_INT(FM_MODE_LISTEN, (int)FM.mode);
}

LS_CASE(w_still_belongs_to_run_sweep)
{
    /* The other half of the fix: RUN SWEEP keeps the key it advertises on its
       own button, so moving squelch off 'w' cannot have taken it away. */
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    FM.mode = FM_MODE_LISTEN;
    ls_scr_fm.enter();
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'm'));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'w'));
    LS_EQ_INT(FM_MODE_SCAN, (int)FM.mode);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'w'));
    LS_EQ_INT(FM_MODE_LISTEN, (int)FM.mode);
}

LS_CASE(fm_mode_picker_reaches_every_fm_receiver_and_nfm_disables_p25_mixing)
{
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    ls_action_register("fm.submode", "s", LS_CAP_TUNE, fm_test_select, "FM mode");
    const fm_mode_t modes[] = {FM_MODE_LISTEN, FM_MODE_WFM, FM_MODE_AM,
                              FM_MODE_POCSAG, FM_MODE_FLEX, FM_MODE_ACARS, FM_MODE_SAME, FM_MODE_APRS};
    FM.mode = FM_MODE_LISTEN;
    ls_scr_fm.enter();
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'm'));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'e'));
    for (int i = 0; i < 8; ++i) {
        LS_CHECK(ls_picker_active());
        for (int j = 0; j < i; ++j) LS_CHECK(ls_picker_key(LS_TK_DOWN, 0));
        LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
        LS_EQ_INT(FM.mode, modes[i]);
        if (i + 1 < 8) LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'e'));
    }
    scan_engine_set_mixed(true);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'e'));
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_EQ_INT(FM.mode, FM_MODE_LISTEN);
    LS_CHECK(!scan_engine_mixed());
}

static bool find_text(const char *text, int *col, int *row);

/* THE MODE STRIP: every receiver mode is a key on the VFO face. A tap is
   that mode on the frequency the dial is on (fm.rx), CW again changes its
   side, D steps along the strip, and F moves the mode's own filter. */
static void draw_pane(const ls_tui_screen_t *scr, tui_rect pane);
static void fm_page_drawn(fm_mode_t mode, int page, tui_rect pane);
static char s_rx_asked[8];
static ls_act_status_t fm_test_rx(const ls_args_t *args, ls_val_t *out)
{
    int rx = -1;
    if (!args->v[0].s || !fm_rx_parse(args->v[0].s, FM.freq_hz, &rx, NULL)) return LS_ACT_BADARG;
    snprintf(s_rx_asked, sizeof(s_rx_asked), "%s", args->v[0].s);
    if (fm_rx_demod(rx) >= 0) { fm_hf_set_demod(fm_rx_demod(rx)); FM.mode = FM_MODE_AM; }
    else FM.mode = rx == FM_RX_WFM ? FM_MODE_WFM : FM_MODE_LISTEN;
    out->kind = LS_VAL_TEXT;
    out->s = args->v[0].s;
    return LS_ACT_OK;
}

/* `word` on row y on its own, not inside another word or "CW-L". */
static bool row_word(const char *word, int y, int *x)
{
    const int n = (int)strlen(word);
    for (int c = 0; c + n <= s_grid_cols; ++c) {
        bool hit = true;
        for (int i = 0; i < n && hit; ++i) hit = (char)g_back[y * W + c + i].ch == word[i];
        if (!hit) continue;
        const char b = c > 0 ? (char)g_back[y * W + c - 1].ch : ' ';
        const char a = (char)g_back[y * W + c + n].ch;
        const bool word_b = (b >= 'A' && b <= 'Z') || b == '-';
        const bool word_a = (a >= 'A' && a <= 'Z') || a == '-';
        if (!word_b && !word_a) { *x = c; return true; }
    }
    return false;
}

/* The strip's row: the one row saying both LSB and DSB. */
static int strip_row(void)
{
    int x;
    for (int y = 0; y < s_grid_rows; ++y)
        if (row_word("LSB", y, &x) && row_word("DSB", y, &x)) return y;
    return -1;
}

LS_CASE(fm_mode_strip_puts_every_receiver_mode_and_its_filter_on_the_face)
{
    ls_action_register("fm.rx", "s", LS_CAP_TUNE, fm_test_rx, "receive mode");
    static const char *const ORDER[] = { "USB", "LSB", "CW", "DSB", "SAM", "AM", "WFM", "NFM" };
    for (int o = 0; o < 2; ++o) {
        seed_fm();
        FM.freq_hz = 14200000;
        fm_page_drawn(FM_MODE_LISTEN, 0, PANES[o]);
        for (unsigned i = 0; i < sizeof(ORDER) / sizeof(ORDER[0]); ++i) {
            int x = -1;
            const int y = strip_row();
            LS_CHECK_MSG(y >= 0, "no mode strip (%s)", o ? "portrait" : "landscape");
            if (y < 0) return;
            LS_CHECK_MSG(row_word(ORDER[i], y, &x), "no %s key", ORDER[i]);
            s_rx_asked[0] = 0;
            LS_CHECK(ls_scr_fm.touch(x, y));
            LS_CHECK_MSG(!strcmp(s_rx_asked, ORDER[i]), "%s asked for '%s'", ORDER[i], s_rx_asked);
            fresh(); draw_pane(&ls_scr_fm, PANES[o]);
        }
        LS_EQ_INT(FM.mode, FM_MODE_LISTEN);

        /* CW, then CW again: the lower side, named on its key. */
        int x = -1, y = strip_row();
        LS_CHECK(row_word("CW", y, &x));
        LS_CHECK(ls_scr_fm.touch(x, y));
        LS_CHECK(!fm_hf_get()->cw_lower);
        fresh(); draw_pane(&ls_scr_fm, PANES[o]);
        y = strip_row();
        LS_CHECK(row_word("CW", y, &x));
        LS_CHECK(ls_scr_fm.touch(x, y));
        LS_CHECK(fm_hf_get()->cw_lower);
        fresh(); draw_pane(&ls_scr_fm, PANES[o]);
        LS_CHECK(row_word("CW-L", strip_row(), &x));
        fm_hf_set_cw_lower(false);

        /* D steps along the strip and round. */
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'd'));
        LS_CHECK(!strcmp(s_rx_asked, "DSB"));
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'd'));
        LS_CHECK(!strcmp(s_rx_asked, "NFM"));
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'D'));
        LS_CHECK(!strcmp(s_rx_asked, "DSB"));

        /* USB's own filter: F one narrower and held at the narrowest, f one
           wider and round. NFM's keeps its own. */
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'D'));
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'D'));
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'D'));
        LS_CHECK(!strcmp(s_rx_asked, "USB"));
        const int was = fm_rx_filter_index(FM_RX_USB);
        const int nfm = fm_rx_filter_index(FM_RX_NFM);
        for (int k = 0; k < 8; ++k) LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'F'));
        LS_EQ_INT(fm_rx_filter_index(FM_RX_USB), 0);
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'f'));
        LS_EQ_INT(fm_rx_filter_index(FM_RX_USB), 1);
        LS_EQ_INT(fm_rx_filter_index(FM_RX_NFM), nfm);
        fresh(); draw_pane(&ls_scr_fm, PANES[o]);
        LS_CHECK(find_text("2.1k", &x, &y));
        fm_rx_set_filter_index(FM_RX_USB, was);
        fm_hf_set_demod(FM_HF_AM);
        ls_scr_fm.leave();
    }
}

/* On the T-Display the SX1262 pages through its I/Q: the receiver's decoder
   and its AUTO, and the packet engine stays with the mesh. */
LS_CASE(fm_pocsag_on_the_t_displays_sx1262_stays_with_the_receiver)
{
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    board_usual();
    ls_field_direct(false);
    ls_rsel_set(LS_RSEL_PAGER, LS_RSEL_LORA);
    FM.mode = FM_MODE_POCSAG;
    FM.freq_hz = 152600000;
    ls_scr_fm.enter();
    ls_scr_fm_show_page(1);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    ls_field_state_t st; ls_field_snapshot(&st);
    LS_CHECK(!st.direct);
    int x, y;
    FM.mode = FM_MODE_FLEX;
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    LS_CHECK(!find_text("needs an SDR", &x, &y));
    FM.mode = FM_MODE_LISTEN;
    ls_rsel_set(LS_RSEL_PAGER, LS_RSEL_NONE);
    ls_scr_fm.leave();
}

/* RADIO on FM is the same list as everywhere, for the job the receiver is
   doing. A pager put on the LoRa chip runs there - the Labs paging engine at
   this frequency - and a mode the chip cannot run takes it back. */
LS_CASE(fm_pocsag_moves_to_the_lora_chip_when_radio_puts_the_pager_there)
{
    lssim_rsel_m5 = true;    /* the SX1262 without I/Q, on its FSK route */
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    ls_action_register("fm.submode", "s", LS_CAP_TUNE, fm_test_select, "FM mode");
    board_usual();
    ls_field_direct(false);
    FM.mode = FM_MODE_POCSAG;
    FM.freq_hz = 152600000;
    ls_scr_fm.enter();
    ls_scr_fm_show_page(0);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    ls_field_state_t st; ls_field_snapshot(&st);
    LS_CHECK(!st.direct);
    int x, y;
    LS_CHECK(find_text("RADIO", &x, &y));
    LS_CHECK(find_text("RTL-SDR", &x, &y));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'r'));
    LS_CHECK(ls_picker_active());
    picker_radio(LS_RSEL_LORA);
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_CHECK(!ls_picker_active());
    LS_EQ_INT(ls_rsel_saved(LS_RSEL_PAGER), LS_RSEL_LORA);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    ls_field_snapshot(&st);
    LS_CHECK(st.direct);
    LS_EQ_INT(st.mode, LS_LAB_POCSAG);
    LS_EQ_INT(st.config.freq_hz, 152600000);
    LS_CHECK(find_text("SX1262", &x, &y));
    ls_scr_fm_show_page(1);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    LS_CHECK(find_text("DECODED PAGES / SX1262", &x, &y));
    /* NFM is the SDR's: the chip goes back to the mesh. */
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'e'));
    LS_CHECK(ls_picker_active());
    picker_row(0);
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_EQ_INT(FM.mode, FM_MODE_LISTEN);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    ls_field_snapshot(&st);
    LS_CHECK(!st.direct);
    ls_scr_fm.leave();
    board_usual();
    lssim_rsel_m5 = false;
}

/* OPTIONS IS THE MODE'S, ON THE RADIO IN USE.

   NFM has a squelch and POCSAG has none; POCSAG on the SDR has four rates
   and no polarity, on the chip two rates and a polarity; a sweep has nothing
   to set and no button. */
LS_CASE(fm_options_follow_the_mode_and_the_radio)
{
    lssim_rsel_m5 = true;    /* the SX1262 without I/Q, on its FSK route */
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    ls_action_register("fm.submode", "s", LS_CAP_TUNE, fm_test_select, "FM mode");
    board_usual();
    ls_field_direct(false);
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 154785000;
    FM.pocsag_auto = true;
    ls_scr_fm.enter();
    ls_scr_fm_show_page(0);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    int x, y;
    LS_CHECK(find_text("OPTIONS", &x, &y));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'o'));
    LS_CHECK(ls_picker_active());
    fresh(); ls_picker_draw(&g_sf, pane);
    LS_CHECK(find_text("NFM OPTIONS / RTL-SDR", &x, &y));
    LS_CHECK(!find_text("SQUELCH", &x, &y));     /* the page has a key for it */
    LS_CHECK(find_text("TONE", &x, &y));
    LS_CHECK(!find_text("BAUD", &x, &y));
    ls_picker_close();

    FM.mode = FM_MODE_POCSAG;
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'o'));
    fresh(); ls_picker_draw(&g_sf, pane);
    LS_CHECK(find_text("POCSAG OPTIONS / RTL-SDR", &x, &y));
    LS_CHECK(!find_text("POLARITY", &x, &y));
    LS_CHECK(!find_text("SQUELCH", &x, &y));
    picker_choose("BAUD", 1);
    LS_CHECK(!FM.pocsag_auto);
    LS_EQ_INT(FM.pocsag_baud, 512);
    LS_CHECK(ls_picker_active());
    ls_picker_close();
    lakeshark_fm_set_baud(0);

    /* The chip: its two rates and the polarity it cannot take both of. */
    ls_rsel_set(LS_RSEL_PAGER, LS_RSEL_LORA);
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'o'));
    fresh(); ls_picker_draw(&g_sf, pane);
    LS_CHECK(find_text("POCSAG OPTIONS / SX1262", &x, &y));
    LS_CHECK(find_text("POLARITY", &x, &y));
    LS_CHECK(!find_text("GAIN", &x, &y));
    picker_choose("POLARITY", 2);                      /* AUTO, NORMAL, INVERTED */
    ls_picker_close();
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    ls_field_state_t st; ls_field_snapshot(&st);
    LS_CHECK(st.direct);
    LS_CHECK(st.config.invert_iq);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'o'));
    picker_choose("POLARITY", 0);
    ls_picker_close();

    /* A sweep: no button, and O is nobody's. */
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'e'));
    picker_row(0);
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    FM.mode = FM_MODE_SCAN;
    fresh(); ls_scr_fm.draw(&g_sf, pane);
    LS_CHECK(!find_text("OPTIONS", &x, &y));
    ls_scr_fm.key(LS_TK_CHAR, 'o');
    LS_CHECK(!ls_picker_active());
    FM.mode = FM_MODE_LISTEN;
    ls_scr_fm.leave();
    board_usual();
    lssim_rsel_m5 = false;
}

/* REF MOVED TO I. O is OPTIONS on every screen the strip is drawn on, and
   UP and DOWN still step the reference. */
LS_CASE(waterfall_ref_is_i_and_o_is_not_the_waterfalls)
{
    const int ref = ls_wf_cfg()->ref;
    LS_CHECK(ls_wf_key(LS_TK_CHAR, 'i'));
    LS_CHECK(ls_wf_cfg()->ref != ref);
    const int after = ls_wf_cfg()->ref;
    LS_CHECK(!ls_wf_key(LS_TK_CHAR, 'o'));
    LS_EQ_INT(ls_wf_cfg()->ref, after);
    LS_CHECK(ls_wf_key(LS_TK_DOWN, 0));
    LS_EQ_INT(ls_wf_cfg()->ref, after - 1);
    while (ls_wf_cfg()->ref > ref) ls_wf_key(LS_TK_DOWN, 0);
    while (ls_wf_cfg()->ref < ref) ls_wf_key(LS_TK_UP, 0);
}

LS_CASE(shared_waterfall_zoom_remaps_retained_rows_and_marker_band)
{
    const tui_rect pane = {1, 2, 113, 24};
    fresh(); grid_for(pane);
    const ls_wf_cfg_t saved = *ls_wf_cfg();
    const uint8_t saved_zoom = ls_wf_zoom();
    ls_wf_cfg_t cfg = saved;
    cfg.grain = LS_WF_GRAIN_PIXEL;
    cfg.paused = false;
    ls_wf_cfg_set(&cfg);
    while (ls_wf_zoom() != 1) LS_CHECK(ls_wf_key(LS_TK_CHAR, 'z'));

    float bins[120];
    for (int i = 0; i < 120; ++i) bins[i] = (float)(i % 8) / 7.0f;
    const ls_wf_feed_t feed = {
        .center_hz = 851000000u, .span_hz = 240000u,
        .floor_db = -110.0f, .top_db = -20.0f, .live = true,
    };
    ls_wf_claim(LS_WF_OWNER_P25, "P25");
    ls_wf_push(LS_WF_OWNER_P25, bins, 120, &feed);
    const uint32_t seq = ls_wf_seq();
    ls_wf_prepare(1300, 700);
    s_fake_images = true;

    tui_frame_begin(&g_sf);
    ls_wf_draw(&g_sf, pane);
    /* Five large keys; the rest of the settings are DISPLAY's. */
    int bx, by;
    static const char *const KEYS[] = { "HOLD", "COLOR", "TUNE", "DISPLAY", "ZOOM 1x" };
    for (int i = 0; i < 5; ++i) LS_CHECK_MSG(find_text(KEYS[i], &bx, &by), "no %s key", KEYS[i]);
    LS_CHECK(ls_wf_touch(bx, by));
    LS_EQ_INT(2, ls_wf_zoom());
    while (ls_wf_zoom() != 1) LS_CHECK(ls_wf_key(LS_TK_CHAR, 'z'));
    tui_frame_begin(&g_sf);
    ls_wf_draw(&g_sf, pane);
    /* Select the left edge of the actual history rectangle below the spectrum. */
    LS_CHECK(ls_wf_touch(s_fake_image_cells.x, s_fake_image_cells.y));
    const uint32_t hz_1x = ls_wf_marker_hz();
    LS_CHECK(s_fake_image_src != NULL);
    const int image_pixels = s_fake_image_w * s_fake_image_h;
    uint16_t *old_pixels = malloc((size_t)image_pixels * sizeof(*old_pixels));
    LS_CHECK(old_pixels != NULL);
    if (old_pixels) memcpy(old_pixels, s_fake_image_src,
                           (size_t)image_pixels * sizeof(*old_pixels));

    LS_CHECK(ls_wf_key(LS_TK_CHAR, 'z'));
    LS_EQ_INT(2, ls_wf_zoom());
    tui_frame_begin(&g_sf);
    ls_wf_draw(&g_sf, pane);
    const uint32_t hz_2x = ls_wf_marker_hz();
    LS_CHECK(hz_2x > hz_1x + 25000u);
    LS_CHECK(s_fake_image_src != NULL);
    LS_CHECK_MSG(old_pixels && memcmp(old_pixels, s_fake_image_src,
                                      (size_t)image_pixels * sizeof(*old_pixels)) != 0,
                 "pixel waterfall did not remap retained history after zoom changed");
    LS_EQ_UINT(seq, ls_wf_seq());
    ls_wf_stats_t stats;
    ls_wf_stats(&stats);
    LS_EQ_INT(1, stats.hist_rows);

    LS_CHECK(ls_wf_key(LS_TK_CHAR, 'z'));
    LS_EQ_INT(4, ls_wf_zoom());
    tui_frame_begin(&g_sf);
    ls_wf_draw(&g_sf, pane);
    const uint32_t hz_4x = ls_wf_marker_hz();
    LS_CHECK(hz_4x > hz_2x + 10000u);
    LS_EQ_UINT(seq, ls_wf_seq());

    while (ls_wf_zoom() != saved_zoom) LS_CHECK(ls_wf_key(LS_TK_CHAR, 'z'));
    free(old_pixels);
    s_fake_images = false;
    s_fake_image_src = NULL;
    ls_wf_cfg_set(&saved);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
}

/* OPENING THE SPECTRUM MUST NOT HIJACK THE RECEIVER.

   It used to force FM_MODE_SCAN on entry, so asking to SEE a signal stopped
   you hearing it - and the page carries a RUN button that does exactly that
   when it is actually wanted. The page opens on whatever the receiver is
   already doing; starting a sweep is a decision, so it is a button. */
LS_CASE(opening_the_fm_spectrum_leaves_the_receiver_where_it_was)
{
    fresh();
    const tui_rect pane = {1, 2, 113, 24};
    grid_for(pane);
    FM.mode = FM_MODE_LISTEN;
    ls_scr_fm.enter();
    ls_scr_fm_show_page(2);
    LS_CHECK_MSG(FM.mode != FM_MODE_SCAN,
                 "opening SPECTRUM put the receiver into SCAN (mode %d)",
                 (int)FM.mode);
    ls_scr_fm.leave();
}

LS_CASE(fm_sweep_can_be_left_by_touch_and_remote_pager_selection)
{
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    ls_action_register("fm.submode", "s", LS_CAP_TUNE, fm_test_select, "FM mode");
    FM.mode = FM_MODE_SCAN;
    ls_scr_fm.enter();
    ls_scr_fm.draw(&g_sf, pane);
    LS_CHECK(ls_scr_fm.touch(pane.x + pane.w / 6, pane.y + pane.h - 4));
    LS_EQ_INT(FM.mode, FM_MODE_LISTEN);
    ls_scr_fm_show_page(2);
    /* Opening the page no longer starts a sweep - it used to, and the owner
       asked for it changed: entering SPECTRUM took a receiver that was
       listening and put it into SCAN, so asking to SEE a signal stopped you
       hearing it. Starting one is the RUN button, which is what the rest of
       this case then exercises. */
    LS_EQ_INT(FM.mode, FM_MODE_LISTEN);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'w'));
    LS_EQ_INT(FM.mode, FM_MODE_SCAN);
    /* The PAGER tab used to put a listening receiver into POCSAG on its own,
       which is a view reaching over and changing what the radio does. It no
       longer does, and outside a pager mode it is not offered at all, so
       asking for it leaves the receiver where it was. */
    ls_scr_fm_show_page(1);
    LS_EQ_INT(FM.mode, FM_MODE_SCAN);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'e'));
    LS_CHECK(ls_picker_key(LS_TK_DOWN, 0));
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_EQ_INT(FM.mode, FM_MODE_WFM);
}

static float s_fm_tuned_mhz;
static int32_t s_fm_tuned_hz;
static void draw_pane(const ls_tui_screen_t *scr, tui_rect pane);

static ls_act_status_t fm_test_freq(const ls_args_t *args, ls_val_t *out)
{
    (void)out;
    s_fm_tuned_hz = args->v[0].i;
    s_fm_tuned_mhz = (float)s_fm_tuned_hz / 1000000.0f;
    return LS_ACT_OK;
}

LS_CASE(fm_tune_split_steps_frequency_and_opens_inline_keypad)
{
    fresh();
    const tui_rect pane = {1, 2, 46, 63};
    grid_for(pane);
    ls_action_register("fm.freq_hz", "i", LS_CAP_TUNE, fm_test_freq, "Frequency");
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 100000000;
    ls_scr_fm.enter();
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'm'));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '['));
    LS_CHECK(fabsf(s_fm_tuned_mhz - 99.9875f) < 0.0001f);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 't'));
    LS_CHECK(!ls_numpad_active());
    int x, y;
    fresh(); draw_pane(&ls_scr_fm, pane);
    LS_CHECK(find_text("FREQUENCY", &x, &y));
    LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
    fresh(); draw_pane(&ls_scr_fm, pane);
    LS_CHECK(!find_text("FREQUENCY", &x, &y));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, ']'));
    LS_CHECK(fabsf(s_fm_tuned_mhz - 100.0125f) < 0.0001f);
    FM.mode = FM_MODE_WFM;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, ']'));
    LS_CHECK(fabsf(s_fm_tuned_mhz - 100.1f) < 0.0001f);
    FM.mode = FM_MODE_ACARS;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '['));
    LS_CHECK(fabsf(s_fm_tuned_mhz - 99.975f) < 0.0001f);
    FM.freq_hz = 24000000;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '['));
    LS_CHECK(s_fm_tuned_mhz == 24.0f);
    FM.freq_hz = 1766000000;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, ']'));
    LS_CHECK(s_fm_tuned_mhz == 1766.0f);
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 154785000;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '['));
    LS_EQ_INT(s_fm_tuned_hz, 154772500);
    FM.freq_hz = (uint32_t)s_fm_tuned_hz;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, ']'));
    LS_EQ_INT(s_fm_tuned_hz, 154785000);
}
#define N_PANES ((int)(sizeof(PANES) / sizeof(PANES[0])))

/* HOME is the app directory, so it draws the app table and nothing else.

   With no apps registered it paints an empty grid, which is not a state the
   firmware can reach - ls_app_count() is six before the TUI takes the screen
   - and testing a launcher against an empty launcher tests none of its
   layout. So the same screens under test are registered as their apps, which
   is also what the firmware does: one table, screen and identity together. */
/* HOME groups open from their tiles: F1-F4 are the tab strip on every screen
   (issue 34). To the top, along to tile n, ENTER - whatever the page size.
   1 RADIO 2 SIGNALS 3 SURVEY 4 NETWORKS 5 FIELD 6 COMMS 7 SYSTEM 8 USER. */
static void home_group(int n)
{
    while (ls_scr_home.key(LS_TK_ESC, 0)) {}
    for (int i = 0; i < 16; i++) ls_scr_home.key(LS_TK_LEFT, 0);
    for (int i = 1; i < n; i++) ls_scr_home.key(LS_TK_RIGHT, 0);
    ls_scr_home.key(LS_TK_ENTER, 0);
}

static void apps_once(void)
{
    static bool done;
    if (done) return;
    done = true;

    static const ls_app_t APPS[N_SCREENS] = {
        { "set",  "SET",  "display, theme", LS_ICON_GEAR,  TUI_BLUE,
          LS_APP_EXTRA, &ls_scr_settings, NULL, &ls_doc_settings },
        { "diag", "DIAG", "health",   LS_ICON_CHIP,   TUI_WHITE,
          LS_APP_EXTRA, &ls_scr_diag, NULL, &ls_doc_diag },
        { "home", "HOME", "directory", LS_ICON_SHARK, TUI_CYAN,
          LS_APP_MAIN, &ls_scr_home, NULL, &ls_doc_home },
        { "fm",   "RECEIVER", "AM FM SSB CW", LS_ICON_WAVE, TUI_YELLOW,
          LS_APP_MAIN, &ls_scr_fm, NULL, &ls_doc_fm },
        { "adsb", "ADSB", "aircraft", LS_ICON_PLANE,  TUI_MAGENTA,
          LS_APP_MAIN, &ls_scr_adsb, NULL, &ls_doc_adsb },
        { "labs", "LORA LABS", "experiments", LS_ICON_LABS, TUI_CYAN,
          LS_APP_EXTRA, &ls_scr_labs, NULL, &ls_doc_labs },
        { "notes", "NOTES", "field notes", LS_ICON_JOURNAL, TUI_GREEN,
          LS_APP_EXTRA, &ls_scr_notes, NULL, &ls_doc_notes },
        { "compass", "COMPASS", "bearings", LS_ICON_COMPASS, TUI_YELLOW,
          LS_APP_EXTRA, &ls_scr_compass, NULL, &ls_doc_compass },
        { "subghz", "SUB-GHZ", "watch", LS_ICON_SUBGHZ, TUI_GREEN,
          LS_APP_EXTRA, &ls_scr_subghz, NULL, &ls_doc_subghz },
        { "update", "UPDATE", "firmware", LS_ICON_UPDATE, TUI_CYAN,
          LS_APP_EXTRA, &ls_scr_update, NULL, &ls_doc_update },
    };
    for (int i = 0; i < N_SCREENS; i++) ls_app_register(&APPS[i]);
}

static void draw_pane(const ls_tui_screen_t *scr, tui_rect pane)
{
    apps_once();
    grid_for(pane);
    scr->draw(&g_sf, pane);
}

/* ---------------------------------------------------------------- cases -- */

/* The splash was disabled on 2026-09-13 by swapping ls_anim_start for
   ls_anim_cancel in ls_app_open - one line inside a 112-file commit, with no
   reason recorded - and this case was added in the same commit to hold the
   new behaviour. It is wanted back, so the case now asserts the splash it
   used to forbid. What it still checks is the part that always mattered: the
   tile that was touched is the app that opened, and the splash is dismissable
   rather than something you have to sit through. */
LS_CASE(home_touch_opens_an_unselected_app_and_plays_its_splash)
{
    apps_once();
    for (int p = 0; p < 2; p++) {
        ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
        home_group(1);
        fresh();
        draw_pane(&ls_scr_home, PANES[p]);
        int xhit = -1, yhit = -1;
        LS_CHECK(find_text("ADSB", &xhit, &yhit));
        LS_CHECK(ls_tile_hit(xhit, yhit) > 0);
        LS_CHECK(ls_scr_home.touch(xhit, yhit));
        LS_EQ_INT(ls_tui_screen_index_of(&ls_scr_adsb), ls_tui_screen_current());
        LS_CHECK(ls_anim_active());
        ls_anim_cancel();   /* leave the next iteration a clean slate */
    }
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
}

static void seed_health(void)
{
    seed_fm();
    seed_adsb();
    p25_health_init();

    p25_health_raw_t raw;
    memset(&raw, 0, sizeof(raw));
    /* Non-zero counters put every "red once it moves" branch on. */
    raw.nid_valid = 1200;   raw.nid_invalid = 7;
    raw.tsbk_valid = 340;   raw.tsbk_invalid = 2;
    raw.usb_read_errors = 3;
    raw.usb_dropped_bytes = 8192;
    raw.audio_drops = 1;    raw.audio_underruns = 2;
    raw.ring_fill = 900;    raw.ring_size = 1024;   /* deliberately near full */
    raw.rf_level_permille = 812;
    raw.cpu_valid = true;   raw.cpu_core0_pct = 94; raw.cpu_core1_pct = 40;
    /* unhandled_total and unhandled_distinct are derived by the snapshot from
       the opcode array, not published, so they are set by publishing opcodes. */
    raw.unhandled[0] = 0x3A;
    raw.unhandled[1] = 0x5C;
    p25_health_publish(&raw, 1000);

    radio_health_init(NULL);
    radio_health_tick();
}

LS_CASE(no_screen_writes_outside_the_rect_it_was_handed)
{
    seed_health();
    for (int s = 0; s < N_SCREENS; s++)
        for (int p = 0; p < N_PANES; p++) {
            if (SCREENS[s]->enter) SCREENS[s]->enter();
            fresh();
            draw_pane(SCREENS[s], PANES[p]);
            LS_CHECK_MSG(escaped(PANES[p]) == 0,
                         "%s escaped its rect on a %dx%d pane (%d cells)",
                         SCREENS[s]->name, PANES[p].w, PANES[p].h,
                         escaped(PANES[p]));
        }
}

/* Lettering, as opposed to the dither texture and the frame. Any printable
   character counts except the vertical rule, because labels carry '%', '/',
   '.' and '-' and stopping at the last letter measured "VOL 65 %" as ending
   at the 5. The dither glyphs are outside printable ASCII and the frame's
   verticals are the only printable thing drawn inside a button's columns. */
static bool centre_ink(char c)
{
    const unsigned char u = (unsigned char)c;
    return u > 32 && u < 127 && u != '|';
}

LS_CASE(every_button_a_real_screen_draws_is_centred)
{
    /* test_tui_button_centre sweeps the shared bar in isolation; this proves
       the screens actually get that bar, at the sizes the hardware hands
       them. A screen that grows its own button drawer is not covered here -
       which is the point. Adopting ls_btn_bar is what buys the check.
       Only rows inside the frame are measured: shortcut badges and the [*]
       state marker live on the border deliberately. */
    seed_health();
    int checked = 0;
    for (int s = 0; s < N_SCREENS; s++)
        for (int p = 0; p < N_PANES; p++) {
            if (SCREENS[s]->enter) SCREENS[s]->enter();
            fresh();
            /* What ls_tui_router_draw does before every frame. These cases
               call scr->draw directly, so without it a screen that draws no
               bar is measured against the previous screen's rects. */
            ls_btn_clear_hits();
            draw_pane(SCREENS[s], PANES[p]);

            for (int slot = 0; slot < 3; slot++)
                for (int i = 0; i < ls_btn_count_slot(slot); i++) {
                    int x = 0, y = 0, w = 0, h = 0;
                    if (!ls_btn_rect_slot(slot, i, &x, &y, &w, &h)) continue;
                    if (x < 0 || y < 0 || x + w > W || y + h > H) continue;

                    const int r0 = h >= 3 ? y + 1 : y;
                    const int r1 = h >= 3 ? y + h - 2 : y + h - 1;
                    for (int r = r0; r <= r1; r++) {
                        int first = -1, last = -1;
                        for (int c = 0; c < w; c++) {
                            if (!centre_ink(g_back[(size_t)r * W + x + c].ch)) continue;
                            if (first < 0) first = c;
                            last = c;
                        }
                        if (first < 0) continue;
                        /* The focus caret sits hard against the left edge,
                           the same way the shortcut badge sits against the
                           right. Neither is part of the label. */
                        if (first == 0 &&
                            g_back[(size_t)r * W + x].ch == '>') {
                            first = -1;
                            for (int c = 1; c < w; c++)
                                if (centre_ink(g_back[(size_t)r * W + x + c].ch))
                                { first = c; break; }
                            if (first < 0) continue;
                        }
                        /* A box too narrow for a bracketed badge puts the
                           shortcut as a bare character against the right
                           edge (see ls_tui_ui.c). That is a right-aligned
                           badge, not part of the label, so drop it before
                           measuring - otherwise every keyed button in a
                           narrow box reads as jammed right. */
                        if (last == w - 1 && last - 1 > first &&
                            !centre_ink(g_back[(size_t)r * W + x + last - 1].ch)) {
                            last = -1;
                            for (int c = first; c <= w - 2; c++)
                                if (centre_ink(g_back[(size_t)r * W + x + c].ch))
                                    last = c;
                        }
                        if (last < first) continue;
                        const tui_cell *line=&g_back[(size_t)r * W+x];
                        if ((line[0].face&(TUI_FACE|TUI_LEFT))==(TUI_FACE|TUI_LEFT) &&
                            (line[w-1].face&TUI_RIGHT)) {
                            /* Measure fractional columns on glass. The cell
                               containing the first glyph can lean left. */
                            int cw;
                            ls_tui_geometry(NULL,NULL,&cw,NULL);
                            if (cw<=0 || cw>15) cw=10;
                            int a=0,b=w-1;
                            while (a<w && (line[a].face&TUI_TEXT)!=TUI_TEXT) a++;
                            while (b>=a && (line[b].face&TUI_TEXT)!=TUI_TEXT) b--;
                            if (a<=b) {
                                int dx=TUI_ATTR_BG(line[a ? a : 1].attr);
                                int l=a*cw+dx-TUI_ATTR_BG(line[0].attr);
                                int rpad=(w-1-b)*cw-dx-TUI_ATTR_BG(line[w-1].attr);
                                checked++;
                                LS_CHECK_MSG(abs(l-rpad)<=1,"%s pixel gaps %d/%d",SCREENS[s]->name,l,rpad);
                                break;
                            }
                        }
                        const int left = first, right = w - 1 - last;
                        const int skew = left > right ? left - right
                                                      : right - left;
                        checked++;
                        LS_CHECK_MSG(skew <= 1,
                                     "%s pane %d slot %d button %d: gaps %d/%d "
                                     "in a %d-wide box", SCREENS[s]->name, p,
                                     slot, i, left, right, w);
                        break;   /* the label row is enough */
                    }
                }
        }

    /* Without this the case passes by looking at nothing the day a screen
       stops drawing a bar, which is how a layout test usually dies. */
    LS_CHECK_MSG(checked >= 8,
                 "only %d labelled buttons examined across all screens",
                 checked);
}

/* Count cells inside `r` that the screen actually changed. */
static int painted(tui_rect r)
{
    int n = 0;
    for (int y = r.y; y < r.y + r.h && y < H; y++)
        for (int x = r.x; x < r.x + r.w && x < W; x++)
            if (g_back[y * W + x].ch != SENTINEL) n++;
    return n;
}

static void fake_ota_publish(void);
LS_CASE(each_screen_actually_paints_its_pane)
{

    seed_health();
    /* UPDATE draws its "not in this build" notice until the OTA values
       exist; a release build has them, so this checks that view. */
    fake_ota_publish();
    static const int REAL[] = { 0, 1 };   /* landscape body, portrait body */

    for (int s = 0; s < N_SCREENS; s++)
        for (unsigned i = 0; i < sizeof(REAL) / sizeof(REAL[0]); i++) {
            tui_rect p = PANES[REAL[i]];
            if (SCREENS[s]->enter) SCREENS[s]->enter();
            fresh();
            draw_pane(SCREENS[s], p);
            int cells = painted(p);
            LS_CHECK_MSG(cells > 2 * (p.w + p.h),
                         "%s painted only %d of %d cells on a %dx%d pane",
                         SCREENS[s]->name, cells, p.w * p.h, p.w, p.h);
        }
}

LS_CASE(calibration_guide_stays_inside_portrait_landscape_and_split_panes)
{
    extern void lssim_field_calibration(int step,int hold,bool failed);
    for(int step=0;step<=7;step++)for(int p=0;p<N_PANES;p++) {
        ls_scr_labs.enter();
        fresh();draw_pane(&ls_scr_labs,PANES[p]);ls_scr_labs.key(LS_TK_CHAR,'k');
        lssim_field_calibration(step<6?step:6,11,step==7);
        fresh();draw_pane(&ls_scr_labs,PANES[p]);
        LS_CHECK_MSG(escaped(PANES[p])==0,"calibration step %d escaped %dx%d",step,PANES[p].w,PANES[p].h);
        ls_scr_labs.leave();
    }
}

static bool grid_has(const char *needle)
{
    int c, r;
    return find_text(needle, &c, &r);
}

LS_CASE(lora_sniff_lists_names_and_opens_a_packet_on_the_sx1262)
{
    extern bool lssim_field_packet(const uint8_t *data, int len, float rssi, float snr);
    for (int p = 0; p < N_PANES; p++) {
        ls_scr_lorasniff.enter();
        uint8_t mt[24] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x78, 0x56, 0x34, 0x12, 1, 2, 3, 4, 0x63, 0x08, 0, 0 };
        LS_CHECK(lssim_field_packet(mt, sizeof(mt), -92.0f, 6.5f));
        const bool big = PANES[p].w >= 24 && PANES[p].h >= 14;
        for (char page = '1'; page <= '3'; page++) {
            ls_scr_lorasniff.key(LS_TK_CHAR, page);
            fresh(); draw_pane(&ls_scr_lorasniff, PANES[p]);
            LS_CHECK_MSG(escaped(PANES[p]) == 0, "sniff page %c escaped %dx%d", page, PANES[p].w, PANES[p].h);
        }
        LS_CHECK_MSG(escaped(PANES[p]) == 0, "sniff list escaped %dx%d", PANES[p].w, PANES[p].h);
        LS_CHECK_MSG(!big || grid_has("!12345678"), "sniff list names no Meshtastic sender on %dx%d", PANES[p].w, PANES[p].h);
        LS_CHECK(ls_scr_lorasniff.key(LS_TK_ENTER, 0));
        fresh(); draw_pane(&ls_scr_lorasniff, PANES[p]);
        LS_CHECK_MSG(escaped(PANES[p]) == 0, "sniff detail escaped %dx%d", PANES[p].w, PANES[p].h);
        LS_CHECK_MSG(!big || (grid_has("FROM") && grid_has("everyone")), "sniff detail lacks its fields on %dx%d", PANES[p].w, PANES[p].h);
        LS_CHECK(ls_scr_lorasniff.key(LS_TK_ESC, 0));
        /* one sender's packets alone, and everyone's again */
        ls_scr_lorasniff.key(LS_TK_CHAR, 'f');
        fresh(); draw_pane(&ls_scr_lorasniff, PANES[p]);
        LS_CHECK_MSG(!big || grid_has("ONLY !12345678"), "ONLY does not name the sender on %dx%d", PANES[p].w, PANES[p].h);
        ls_scr_lorasniff.key(LS_TK_CHAR, 'f');
        fresh(); draw_pane(&ls_scr_lorasniff, PANES[p]);
        LS_CHECK_MSG(!big || !grid_has("ONLY !12345678"), "ONLY stayed on %dx%d", PANES[p].w, PANES[p].h);
        ls_scr_lorasniff.leave();
        LS_CHECK(!lssim_field_packet(mt, sizeof(mt), -92.0f, 6.5f));
    }
}

LS_CASE(zigbee_alone_says_it_needs_the_lr2021_and_stays_inside)
{
    for (int p = 0; p < N_PANES; p++) {
        ls_scr_zigbee.enter();
        fresh(); draw_pane(&ls_scr_zigbee, PANES[p]);
        LS_CHECK_MSG(escaped(PANES[p]) == 0, "zigbee escaped %dx%d", PANES[p].w, PANES[p].h);
        LS_CHECK_MSG(PANES[p].w < 24 || PANES[p].h < 14 || grid_has("LR2021"), "zigbee does not say what it needs on %dx%d", PANES[p].w, PANES[p].h);
        for (char page = '1'; page <= '3'; page++) {
            ls_scr_zigbee.key(LS_TK_CHAR, page);
            fresh(); draw_pane(&ls_scr_zigbee, PANES[p]);
            LS_CHECK_MSG(escaped(PANES[p]) == 0, "zigbee page %c escaped %dx%d", page, PANES[p].w, PANES[p].h);
        }
        ls_scr_zigbee.key(LS_TK_ENTER, 0);
        ls_scr_zigbee.key(LS_TK_CHAR, 'w');
        fresh(); draw_pane(&ls_scr_zigbee, PANES[p]);
        LS_CHECK(escaped(PANES[p]) == 0);
        ls_scr_zigbee.leave();
    }
}

LS_CASE(dect_alone_says_it_needs_the_lr2021_and_stays_inside)
{
    for (int p = 0; p < N_PANES; p++) {
        ls_scr_dect.enter();
        for (char page = '1'; page <= '2'; page++) {
            ls_scr_dect.key(LS_TK_CHAR, page);
            fresh(); draw_pane(&ls_scr_dect, PANES[p]);
            LS_CHECK_MSG(escaped(PANES[p]) == 0, "dect page %c escaped %dx%d", page, PANES[p].w, PANES[p].h);
            LS_CHECK_MSG(PANES[p].w < 36 || PANES[p].h < 16 || grid_has("LR2021"), "dect does not say what it needs on %dx%d", PANES[p].w, PANES[p].h);
        }
        ls_scr_dect.key(LS_TK_CHAR, 'g');
        ls_scr_dect.key(LS_TK_CHAR, 's');
        fresh(); draw_pane(&ls_scr_dect, PANES[p]);
        LS_CHECK(escaped(PANES[p]) == 0);
        ls_scr_dect.leave();
    }
}

LS_CASE(drones_log_keeps_links_after_they_fade_and_takes_alerts_while_closed)
{
    extern const ls_tui_screen_t ls_scr_drones;
    extern bool ls_drone_watch_fake_notice(uint64_t id);
    extern bool ls_drone_watch_enable(bool on);
    const tui_rect p = tui_rect_make(0, 0, 52, 70);
    ls_scr_drones.enter();
    ls_shim_time_advance(300000);
    fresh(); draw_pane(&ls_scr_drones, p);
    LS_CHECK(ls_scr_drones.key(LS_TK_CHAR, '5'));
    fresh(); draw_pane(&ls_scr_drones, p);
    LS_CHECK_MSG(grid_has("CONTACT LOG 4"), "the log does not hold the four links heard");
    LS_CHECK(escaped(p) == 0);
    ls_drone_watch_enable(false);
    ls_shim_time_advance(300000);
    fresh(); draw_pane(&ls_scr_drones, p);
    LS_CHECK_MSG(grid_has("CONTACT LOG 4"), "links left the log when they faded");
    LS_CHECK(ls_scr_drones.key(LS_TK_CHAR, 'c'));
    fresh(); draw_pane(&ls_scr_drones, p);
    LS_CHECK(grid_has("No contacts yet."));
    ls_scr_drones.leave();
    LS_CHECK(ls_drone_watch_fake_notice(103));
    ls_scr_drones.enter();
    ls_drone_watch_enable(false);
    ls_shim_time_advance(300000);
    fresh(); draw_pane(&ls_scr_drones, p);
    LS_CHECK_MSG(grid_has("CONTACT LOG 1"), "an alert heard while closed did not reach the log");
    ls_scr_drones.key(LS_TK_CHAR, 'c');
    ls_scr_drones.key(LS_TK_CHAR, '1');
    ls_scr_drones.leave();
}

/* A signal that is no drone by itself: named as one, and nowhere counted as a link. */
LS_CASE(drones_shows_a_lone_wide_signal_as_a_signal)
{
    extern const ls_tui_screen_t ls_scr_drones;
    extern bool ls_drone_watch_enable(bool on);
    putenv((char *)"LSSIM_DW=wide");
    for (int i = 0; i < N_PANES; i++) {
        ls_scr_drones.enter();
        ls_drone_watch_enable(true);
        ls_scr_drones.key(LS_TK_CHAR, '1');
        for (int k = 0; k < 2; k++) { ls_shim_time_advance(300000); fresh(); draw_pane(&ls_scr_drones, PANES[i]); }     /* two rounds of sweeps */
        const bool big = PANES[i].w >= 48 && PANES[i].h >= 30;
        LS_CHECK(escaped(PANES[i]) == 0);
        LS_CHECK_MSG(!big || (grid_has("SIGNAL") && grid_has("10 MHz at 2460") && grid_has("NO DRONE BY ITSELF")), "%dx%d", PANES[i].w, PANES[i].h);
        LS_CHECK_MSG(!grid_has("LINKS HEARD") && !grid_has("1 link heard") && !grid_has("POSSIBLE"), "%dx%d", PANES[i].w, PANES[i].h);
        ls_drone_watch_enable(false);
        ls_scr_drones.key(LS_TK_CHAR, '5'); ls_scr_drones.key(LS_TK_CHAR, 'c');       /* the log is the next case's */
        ls_scr_drones.key(LS_TK_CHAR, '1');
        ls_scr_drones.leave();
    }
    ls_shim_time_advance(61000000);         /* a signal stays for a minute: not into the next case */
    putenv((char *)"LSSIM_DW=");
}

LS_CASE(adsb_flight_log_keeps_aircraft_after_they_leave_the_list)
{
    seed_adsb();
    for (int s = 0; s < 6; s++) {
        adsb_aircraft_t *a = (adsb_aircraft_t *)adsb_state_get(s);
        a->last_seen_us = esp_timer_get_time();
        a->altitude = 31000 + s * 100;
        a->altitude_valid = true;
    }
    snprintf(((adsb_aircraft_t *)adsb_state_get(0))->callsign, 9, "AAL1234 ");
    const tui_rect p = tui_rect_make(0, 0, 52, 70);
    ls_scr_adsb.enter();
    ls_shim_time_advance(600000);
    fresh(); draw_pane(&ls_scr_adsb, p);
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'l'));
    fresh(); draw_pane(&ls_scr_adsb, p);
    LS_CHECK_MSG(grid_has("FLIGHT LOG 6"), "the flight log does not hold the six aircraft heard");
    LS_CHECK_MSG(grid_has("AAL1234"), "the flight log lost the callsign");
    LS_CHECK(escaped(p) == 0);
    adsb_state_init();
    ls_shim_time_advance(600000);
    fresh(); draw_pane(&ls_scr_adsb, p);
    LS_CHECK_MSG(grid_has("FLIGHT LOG 6"), "aircraft left the flight log when they aged out");
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'c'));
    fresh(); draw_pane(&ls_scr_adsb, p);
    LS_CHECK(grid_has("No flights yet."));
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'l'));
    fresh(); draw_pane(&ls_scr_adsb, p);
    LS_CHECK(!grid_has("FLIGHT LOG"));
    ls_scr_adsb.leave();
}

/* One row of the grid as a string, so an assertion can name what should be on
   the glass instead of just counting painted cells. */
static void row_text(int y, char *out, size_t n)
{
    size_t k = 0;
    for (int x = 0; x < W && k + 1 < n; x++) out[k++] = g_back[y * W + x].ch;
    while (k > 0 && out[k - 1] == ' ') k--;
    out[k] = 0;
}

/* QUICK and the receiver panel can repeat a tile's label. */
static bool find_tile_text(const char *label, int *x, int *y)
{
    char line[W + 1];
    for (int row = 0; row < H; row++) {
        row_text(row, line, sizeof(line));
        for (char *p = strstr(line, label); p; p = strstr(p + 1, label)) {
            int col = (int)(p - line);
            if (ls_tile_hit(col, row) >= 0) {
                *x = col;
                *y = row;
                return true;
            }
        }
    }
    return false;
}

LS_CASE(home_landscape_tiles_keep_their_labels)
{
    apps_once();
    if (ls_scr_home.enter) ls_scr_home.enter();
    fresh();
    draw_pane(&ls_scr_home, PANES[0]);   /* landscape body, 113x24 */

    static const struct {
        int group;           /* home_group() */
        const char *label;
        bool advanced;
    } tiles[] = {
        { 7, "SET", false },      { 7, "DIAG", true },
        { 2, "SUB-GHZ", false },  { 1, "RECEIVER", false },
        { 1, "ADSB", false },     { 2, "LORA LABS", false },
        { 5, "NOTES", false },
    };
    for (unsigned i = 0; i < sizeof(tiles) / sizeof(tiles[0]); i++) {
        home_group(tiles[i].group);
        if (tiles[i].advanced) {
            ls_scr_home.key(LS_TK_CHAR, 'a');
            ls_scr_home.key(LS_TK_ENTER, 0);
        }
        fresh();
        draw_pane(&ls_scr_home, PANES[0]);
        int x, y;
        LS_CHECK_MSG(find_tile_text(tiles[i].label, &x, &y),
                     "%s's tile has no visible name in landscape", tiles[i].label);
    }
}

LS_CASE(a_landscape_tile_shows_its_whole_icon_not_a_crop)
{

    static const ls_tile_t TILES[11] = {
        { "P25",  "trunking",  LS_ICON_TOWER, TUI_GREEN,   false },
        { "FM",   "analogue",  LS_ICON_WAVE,  TUI_YELLOW,  false },
        { "ADSB", "aircraft",  LS_ICON_PLANE, TUI_MAGENTA, false },
        { "REC",  "capture",   LS_ICON_RECORD, TUI_RED,    false },
        { "DIAG", "health",    LS_ICON_CHIP,  TUI_WHITE,   false },
        { "SET",  "display",   LS_ICON_GEAR,  TUI_BLUE,    false },
        { "GPS",  "position",  LS_ICON_SAT,   TUI_YELLOW,  false },
        { "MAP",  "charts",    LS_ICON_MAP,   TUI_GREEN,   false },
        { "FALLS","spectrum",  LS_ICON_FALLS, TUI_BLUE,    false },
        { "MESH", "lora",      LS_ICON_MESH,  TUI_CYAN,    false },
        { "RADIOS","power",    LS_ICON_POWER, TUI_RED,     false },
    };

    /* The landscape body, minus the receiver panel on the right. */
    const tui_rect area = tui_rect_make(1, 2, 80, 24);

    fresh();
    ls_tile_grid(&g_sf, area, TILES, 11, -1);

    int cols = 0, rows = 0;
    ls_tile_shape(&cols, &rows);
    LS_CHECK_MSG(rows >= 1 && cols >= 1, "the grid drew nothing at all");
    if (rows < 1) return;

    /* Two borders, the art, and a row for the name. */
    const int per_row = area.h / rows;
    const int need = 2 + LS_ICON_ROWS + 1;
    LS_CHECK_MSG(per_row >= need,
                 "%d rows of tiles in %d gives each one %d rows, and a whole "
                 "icon with its name needs %d - the art is being cropped",
                 rows, area.h, per_row, need);

    /* An icon has a width as well, and a grid that solved the height by
       making the tiles too narrow would have moved the fault, not fixed it. */
    const int per_col = area.w / cols;
    LS_CHECK_MSG(per_col >= LS_ICON_COLS + 3,
                 "%d columns of tiles in %d gives each one %d, and the art is "
                 "%d wide", cols, area.w, per_col, LS_ICON_COLS);
}

LS_CASE(adsb_age_reflects_last_seen_not_a_constant_zero)
{
    apps_once();
    adsb_state_init();
    adsb_aircraft_t *a = adsb_state_find_or_create(0xABCDEFu);
    LS_CHECK(a != NULL);
    a->altitude = 30000;
    a->velocity = 0;
    a->heading = 0;

    const int64_t t0 = esp_timer_get_time();

    a->last_seen_us = t0;
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);   /* landscape body, 113x24 */
    static tui_cell just_seen[W * H];
    memcpy(just_seen, g_back, sizeof(just_seen));

    a->last_seen_us = t0 - 30 * 1000000LL;
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);

    LS_CHECK_MSG(memcmp(just_seen, g_back, sizeof(just_seen)) != 0,
                 "the row is identical whether the contact was seen just now "
                 "or 30 seconds ago - AGE regressed to a constant");
}

/* The hint has promised "ENTER details" since before there was a
   details page behind it. Pinned at the grid level: ENTER must swap the
   AIRCRAFT list for a page naming the selected contact's own ICAO and
   callsign, and ESC must hand the list back. */
LS_CASE(adsb_enter_opens_detail_esc_returns_to_the_list)
{
    apps_once();
    adsb_state_init();
    adsb_aircraft_t *a = adsb_state_find_or_create(0x123456u);
    LS_CHECK(a != NULL);
    snprintf(a->callsign, sizeof(a->callsign), "N42Q");
    a->altitude = 5500;
    a->last_seen_us = esp_timer_get_time();
    adsb_select_set_icao(a->icao);

    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);
    char line[W + 1];
    bool saw_list = false;
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (strstr(line, "AIRCRAFT")) saw_list = true;
    }
    LS_CHECK_MSG(saw_list, "expected the list title before ENTER");

    LS_CHECK(ls_scr_adsb.key(LS_TK_ENTER, 0));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);
    bool saw_icao = false, saw_callsign = false;
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (strstr(line, "123456")) saw_icao = true;
        if (strstr(line, "N42Q")) saw_callsign = true;
    }
    LS_CHECK_MSG(saw_icao, "ENTER did not open a page naming the contact");
    LS_CHECK_MSG(saw_callsign, "the detail page did not show the callsign");

    LS_CHECK(ls_scr_adsb.key(LS_TK_ESC, 0));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);
    saw_list = false;
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (strstr(line, "AIRCRAFT")) saw_list = true;
    }
    LS_CHECK_MSG(saw_list, "ESC did not return to the list");

    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

/* ZOOM and FOLLOW stay on the bar over the details, so the map they act on
   stays too; and the list has its level beside the messages. */
LS_CASE(adsb_details_keep_the_map_and_the_list_shows_the_level)
{
    apps_once();
    adsb_state_init();
    adsb_aircraft_t *a = adsb_state_find_or_create(0x123456u);
    LS_CHECK(a != NULL);
    snprintf(a->callsign, sizeof(a->callsign), "TEST1");
    a->last_seen_us = esp_timer_get_time();
    adsb_state_level(a, 0, 2, -231);
    adsb_select_set_icao(a->icao);
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);
    char line[W + 1];
    bool level = false, map = false, facts = false;
    for (int y = 0; y < H; y++) { row_text(y, line, sizeof(line)); if (strstr(line, "TEST1") && strstr(line, " -23")) level = true; }
    LS_CHECK_MSG(level, "the list does not show the level");
    LS_CHECK(ls_scr_adsb.key(LS_TK_ENTER, 0));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);
    for (int y = 0; y < H; y++) { row_text(y, line, sizeof(line)); if (strstr(line, "MINI MAP")) map = true; if (strstr(line, "TRUST")) facts = true; }
    LS_CHECK_MSG(map && facts, "the details lost the map or their figures");
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
    adsb_state_init();
}

LS_CASE(adsb_radar_does_not_merge_two_close_labels)
{
    apps_once();
    adsb_state_init();
    adsb_aircraft_t *a1 = adsb_state_find_or_create(0x100001u);
    adsb_aircraft_t *a2 = adsb_state_find_or_create(0x100002u);
    LS_CHECK(a1 != NULL && a2 != NULL);
    snprintf(a1->callsign, sizeof(a1->callsign), "AAA111");
    snprintf(a2->callsign, sizeof(a2->callsign), "BB22");
    a1->pos_valid = a2->pos_valid = true;
    a1->lat = a2->lat = 28.5955f;
    a1->lon = a2->lon = -81.2583f;
    a1->altitude = a2->altitude = 10000;
    a1->last_seen_us = a2->last_seen_us = esp_timer_get_time();

    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);   /* landscape body - the radar half draws */

    /* Both callsigns legitimately appear in the AIRCRAFT list beside the
       radar - "BB22" in the CALLSIGN column is correct there and would be a
       false failure if the whole row were searched. Only the radar's own
       columns, to the right of the split draw() uses, say anything about
       whether the collision check worked. */
    const int radar_x = PANES[0].x + PANES[0].w / 2;
    char line[W + 1];
    bool saw_first = false, saw_second = false, saw_merge = false;
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        const int n = (int)strlen(line);
        const char *radar_part = radar_x < n ? line + radar_x : "";
        if (strstr(radar_part, "AAA111")) saw_first = true;
        if (strstr(radar_part, "BB22")) saw_second = true;
        /* The exact corruption the old code produced: the second label
           overwriting the front of the first and leaving its tail intact.
           Checked over the whole row since a corrupted string is not
           something the list would ever legitimately contain either. */
        if (strstr(line, "BB2211")) saw_merge = true;
    }
    LS_CHECK_MSG(saw_first, "the first contact's label should still be drawn");
    LS_CHECK_MSG(!saw_second, "a stacked contact's label should be skipped, "
                 "not drawn over the one already there");
    LS_CHECK_MSG(!saw_merge, "the two labels merged into one corrupted string");

    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

LS_CASE(adsb_portrait_has_a_radar_under_a_list_that_holds_sixteen)
{
    apps_once();
    adsb_state_init();
    for (uint32_t i = 0; i < 16; i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(0xB00000u + i);
        LS_CHECK(a != NULL);
        if (!a) continue;
        a->altitude = 1000 + 1000 * (int)i;
        a->last_seen_us = esp_timer_get_time();
    }
    adsb_select_set_icao(0xB00000u + 16 - 1);

    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);       /* portrait body, 46x63 */

    int list_y = -1, radar_y = -1, rows = 0;
    char line[W + 1];
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (list_y < 0 && strstr(line, "AIRCRAFT")) list_y = y;
        if (radar_y < 0 && strstr(line, "- MINI MAP ")) radar_y = y;
        for (uint32_t i = 0; i < 16; i++) {
            char hex[8];
            snprintf(hex, sizeof(hex), "%06lX", (unsigned long)(0xB00000u + i));
            if (strstr(line, hex)) { rows++; break; }
        }
    }
    LS_CHECK_MSG(list_y >= 0, "no AIRCRAFT list on the portrait body");
    LS_CHECK_MSG(radar_y > list_y,
                 "portrait should draw a RADAR under the AIRCRAFT list "
                 "(list at row %d, radar at row %d)", list_y, radar_y);
    LS_CHECK_MSG(rows == 16,
                 "%d of %d contacts on screen - portrait must not scroll",
                 rows, 16);
    LS_EQ_INT(0, escaped(PANES[1]));

    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

static bool find_text(const char *text, int *col, int *row);

LS_CASE(adsb_radar_tap_picks_the_nearest_contact_and_a_second_opens_it)
{
    apps_once();
    adsb_state_init();
    adsb_aircraft_t *n = adsb_state_find_or_create(0xC00001u);
    adsb_aircraft_t *s = adsb_state_find_or_create(0xC00002u);
    LS_CHECK(n != NULL && s != NULL);
    if (!n || !s) return;
    snprintf(n->callsign, sizeof(n->callsign), "NORTH1");
    snprintf(s->callsign, sizeof(s->callsign), "SOUTH2");
    n->pos_valid = s->pos_valid = true;
    n->lat = 28.6955f;                          /* home is 28.54, -81.38 */
    s->lat = 28.3955f;
    n->lon = s->lon = -81.3800f;
    n->altitude = s->altitude = 3000;
    n->last_seen_us = s->last_seen_us = esp_timer_get_time();
    adsb_select_set_icao(n->icao);

    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);       /* portrait body, 46x63 */

    /* Where the radar drew SOUTH2: a label starts one cell right of its dot.
       Only rows below the radar's title - the list above names both. */
    int radar_y = -1, dot_x = -1, dot_y = -1;
    char line[W + 1];
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (radar_y < 0) {
            if (strstr(line, "- MINI MAP ")) radar_y = y;
            continue;
        }
        const char *p = strstr(line, "SOUTH2");
        if (p) { dot_x = (int)(p - line) - 1; dot_y = y; break; }
    }
    LS_CHECK_MSG(dot_y > radar_y && dot_x >= 0,
                 "SOUTH2 was not drawn on the portrait radar");
    LS_CHECK(ls_scr_adsb.touch != NULL);
    if (dot_y < 0 || dot_x < 0 || !ls_scr_adsb.touch) return;

    LS_CHECK(ls_scr_adsb.touch(dot_x + 2, dot_y + 1));
    LS_EQ_UINT(0xC00002u, adsb_select_get_icao());

    LS_CHECK(ls_scr_adsb.touch(dot_x, dot_y));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);
    bool saw_page = false, saw_list = false;
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (strstr(line, "C00002")) saw_page = true;
        if (strstr(line, "AIRCRAFT")) saw_list = true;
    }
    LS_CHECK_MSG(saw_page && !saw_list,
                 "a second tap on the picked contact should open its page");

    /* A row tap opens that aircraft directly, regardless of selection. */
    LS_CHECK(ls_scr_adsb.key(LS_TK_ESC, 0));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);
    int list_x,list_y;
    LS_CHECK(find_text("AIRCRAFT",&list_x,&list_y));
    LS_CHECK(ls_scr_adsb.touch(PANES[1].x + 2, list_y + 2));
    LS_EQ_UINT(0xC00001u, adsb_select_get_icao());

    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

static int find_row_text(const char *text)
{
    char line[W + 1];
    for (int y = 0; y < H; y++) {
        row_text(y, line, sizeof(line));
        if (strstr(line, text)) return y;
    }
    return -1;
}

LS_CASE(adsb_visible_touch_controls_open_step_and_return)
{
    seed_adsb();
    ls_scr_adsb.leave();
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);
    const int controls = find_row_text("DETAILS");
    LS_CHECK(controls >= 0);
    if (controls < 0) return;
    const uint32_t first = adsb_select_get_icao();
    LS_CHECK(ls_scr_adsb.touch(PANES[1].x + PANES[1].w - 3, controls));
    LS_CHECK(adsb_select_get_icao() != first);
    LS_CHECK(ls_scr_adsb.touch(PANES[1].x + PANES[1].w / 2, controls));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);
    LS_CHECK(find_row_text("CALLSIGN") >= 0);
    LS_CHECK(find_row_text("BACK") >= 0);
    LS_CHECK(ls_scr_adsb.touch(PANES[1].x + PANES[1].w / 2, controls));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[1]);
    LS_CHECK(find_row_text("AIRCRAFT") >= 0);
    ls_scr_adsb.leave();
}

/* Two aircraft with fresh positions: one nine miles north of home, which is
   selected, and one under three miles south, the nearer. */
static void seed_follow_traffic(void)
{
    adsb_state_init();
    /* A position stamped 0 is "never" to the map: the fake clock has to
       have started for these to be traffic. */
    if (esp_timer_get_time() <= 0) ls_shim_time_set(10000000);
    const int64_t now = esp_timer_get_time();
    static const struct { uint32_t icao; const char *call; float lat; } T[] = {
        { 0xD00001u, "NORTH1", 28.6955f }, { 0xD00002u, "SOUTH2", 28.4955f },
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(T[i].icao);
        if (!a) continue;
        snprintf(a->callsign, sizeof(a->callsign), "%s", T[i].call);
        a->lat = T[i].lat;
        a->lon = -81.3800f;
        a->pos_valid = true;
        a->pos_ts_us = a->last_seen_us = now;
        a->altitude = 5000;
    }
    adsb_select_set_icao(0xD00001u);
}

static void seed_sort_traffic(void)
{
    adsb_state_init();
    const int64_t now = esp_timer_get_time();
    static const struct { uint32_t icao; const char *call; int alt; } T[] = {
        { 0xE00001u, "HIGH1", 34000 }, { 0xE00002u, "LOW2", 2500 }, { 0xE00003u, "MID3", 12000 },
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(T[i].icao);
        if (!a) continue;
        snprintf(a->callsign, sizeof(a->callsign), "%s", T[i].call);
        a->altitude = T[i].alt;
        a->altitude_valid = true;
        a->altitude_ts_us = a->last_seen_us = now;
    }
    adsb_select_set_icao(0xE00001u);
}

static void adsb_sort_step(void)
{
    ls_picker_close();
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'o'));
    picker_find("DISPLAY");
    ls_picker_key(LS_TK_ENTER, 0);
    static int at;
    picker_choose("SORT", at = (at + 1) % 3);
    ls_picker_close();
}

LS_CASE(adsb_sort_lowest_orders_the_list_and_down_follows_what_is_shown)
{
    apps_once();
    seed_sort_traffic();
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    const int t_high = find_row_text("HIGH1"), t_low = find_row_text("LOW2"), t_mid = find_row_text("MID3");
    LS_CHECK(t_high >= 0 && t_low >= 0 && t_mid >= 0);
    LS_CHECK(t_high < t_low && t_low < t_mid);

    adsb_sort_step();
    adsb_sort_step();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    const int s_low = find_row_text("LOW2"), s_mid = find_row_text("MID3"), s_high = find_row_text("HIGH1");
    LS_CHECK_MSG(s_low >= 0 && s_low < s_mid && s_mid < s_high,
                 "LOWEST should list LOW2, MID3, HIGH1 top to bottom (rows %d %d %d)", s_low, s_mid, s_high);

    adsb_select_set_icao(0xE00002u);
    LS_CHECK(ls_scr_adsb.key(LS_TK_DOWN, 0));
    LS_EQ_UINT(adsb_select_get_icao(), 0xE00003u);
    LS_CHECK(ls_scr_adsb.key(LS_TK_DOWN, 0));
    LS_EQ_UINT(adsb_select_get_icao(), 0xE00001u);
    LS_CHECK(ls_scr_adsb.key(LS_TK_DOWN, 0));
    LS_EQ_UINT(adsb_select_get_icao(), 0xE00002u);
    LS_CHECK(ls_scr_adsb.key(LS_TK_UP, 0));
    LS_EQ_UINT(adsb_select_get_icao(), 0xE00001u);

    adsb_sort_step();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    LS_CHECK(find_row_text("HIGH1") < find_row_text("LOW2"));
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

LS_CASE(adsb_sort_nearest_puts_the_closest_to_home_first)
{
    apps_once();
    seed_follow_traffic();
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    LS_CHECK(find_row_text("NORTH1") < find_row_text("SOUTH2"));
    adsb_sort_step();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    const int south = find_row_text("SOUTH2"), north = find_row_text("NORTH1");
    LS_CHECK_MSG(south >= 0 && south < north, "NEAREST should list SOUTH2 first (rows %d %d)", south, north);
    adsb_sort_step();
    adsb_sort_step();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    LS_CHECK(find_row_text("NORTH1") < find_row_text("SOUTH2"));
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

LS_CASE(adsb_an_emergency_squawk_is_red_in_the_list_and_named_in_its_title)
{
    apps_once();
    seed_sort_traffic();
    adsb_aircraft_t *a = adsb_state_find_or_create(0xE00003u);
    LS_CHECK(a != NULL);
    adsb_state_set_squawk(a, 7700);
    adsb_state_set_squawk(a, 7700);
    adsb_select_set_icao(0xE00001u);
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);

    int x, y;
    LS_CHECK(find_text("MID3 EMERGENCY", &x, &y));
    const int title = find_row_text("AIRCRAFT");
    LS_EQ_INT(y, title);
    const int row = find_row_text("E00003");
    LS_CHECK(row >= 0);
    char line[W + 1];
    row_text(row, line, sizeof(line));
    const int col = (int)(strstr(line, "E00003") - line);
    LS_EQ_UINT(g_back[row * W + col].attr >> 4, TUI_RED);

    const int calm = find_row_text("E00002");
    row_text(calm, line, sizeof(line));
    const int ccol = (int)(strstr(line, "E00002") - line);
    LS_CHECK((g_back[calm * W + ccol].attr >> 4) != TUI_RED);

    adsb_select_set_icao(0xE00003u);
    LS_CHECK(ls_scr_adsb.key(LS_TK_ENTER, 0));
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    LS_CHECK(find_text("7700  EMERGENCY", &x, &y));
    LS_CHECK(ls_scr_adsb.key(LS_TK_ESC, 0));
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

LS_CASE(adsb_an_emergency_status_report_without_a_squawk_is_shown_and_ages_out)
{
    apps_once();
    seed_sort_traffic();
    adsb_aircraft_t *a = adsb_state_find_or_create(0xE00002u);
    LS_CHECK(a != NULL);
    adsb_state_set_emergency(a, 2);
    adsb_state_set_emergency(a, 2);
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    int x, y;
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    LS_CHECK(find_text("LOW2 MEDICAL", &x, &y));
    ls_shim_time_advance(61 * 1000000LL);
    a->last_seen_us = esp_timer_get_time();
    fresh(); draw_pane(&ls_scr_adsb, PANES[0]);
    LS_CHECK(!find_text("MEDICAL", &x, &y));
    ls_shim_time_advance(-61 * 1000000LL);
    a->last_seen_us = esp_timer_get_time();
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

/* FOLLOW: F, or its button, steps FIT ALL, SELECTED, NEAREST, OFF and round;
   the ADS-B app is handed each choice to keep, and the mini map says what it
   has hold of. */
LS_CASE(adsb_follow_steps_on_f_and_its_button_and_the_mini_map_says_which)
{
    apps_once();
    seed_follow_traffic();
    adsb_set_map_follow(LS_FOLLOW_ALL);
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    int x, y;
    fresh(); draw_pane(&ls_scr_adsb, PANES[1]);
    LS_CHECK(find_text("FIT ALL 2", &x, &y));
    LS_CHECK(find_text("FOLLOW", &x, &y));

    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'f'));
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_SELECTED);
    fresh(); draw_pane(&ls_scr_adsb, PANES[1]);
    LS_CHECK(find_text("SELECTED NORTH1", &x, &y));

    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'F'));
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_NEAREST);
    fresh(); draw_pane(&ls_scr_adsb, PANES[1]);
    LS_CHECK(find_text("NEAREST SOUTH2", &x, &y));

    /* The button is the same step. Its label is the first FOLLOW down the
       screen, above the mini map's. */
    LS_CHECK(find_text("FOLLOW", &x, &y));
    LS_CHECK(ls_scr_adsb.touch(x + 1, y));
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_OFF);
    fresh(); draw_pane(&ls_scr_adsb, PANES[1]);
    LS_CHECK(find_text("FOLLOW OFF", &x, &y));
    LS_CHECK(find_text("FOLLOW", &x, &y));
    LS_CHECK(ls_scr_adsb.touch(x + 1, y));
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_ALL);
    LS_EQ_INT(0, escaped(PANES[1]));
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

int  lakeshark_adsb_gain_tenths(void);
void lakeshark_adsb_set_gain(int tenths);
extern bool ls_test_modes_session;
extern ls_lora_modes_tuning_t ls_test_modes_tuning;
static double read_zoom(void) { return ls_map_zoom(); }
static double read_speaker(void) { return audio_volume_get(); }
static double read_gain(void) { return lakeshark_adsb_gain_tenths(); }
static double read_boost(void) { return ls_test_modes_tuning.boost; }

/* `n` presses of LEFT or RIGHT on the level under the cursor. The value may
   only move the way pressed - one that came round to the far end would move
   back - and `end` is where it stopped. */
static bool level_holds(ls_tk_t k, int n, double (*read)(void), double *end)
{
    double was = read();
    for (int i = 0; i < n; i++) {
        ls_picker_key(k, 0);
        const double now = read();
        if (k == LS_TK_RIGHT ? now < was : now > was) return false;
        was = now;
    }
    *end = was;
    return true;
}

/* Into OPTIONS on ADS-B, the list `menu` in it and the row `row` there. */
static void adsb_options_at(const char *menu, const char *row)
{
    ls_picker_close();
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR, 'o'));
    picker_find(menu);
    ls_picker_key(LS_TK_ENTER, 0);
    picker_find(row);
}

/* Every level in ADS-B's OPTIONS steps with < and > and stops at its ends,
   never coming round to the other: MAP ZOOM with FOLLOW picking the zoom and
   without, the speaker, the HackRF's gain and the LR2021's boost. FOLLOW
   itself is a list of four. */
LS_CASE(adsb_options_levels_stop_at_their_ends_and_follow_is_a_list)
{
    apps_once();
    seed_follow_traffic();
    adsb_set_map_follow(LS_FOLLOW_ALL);
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    fresh(); draw_pane(&ls_scr_adsb, PANES[1]);
    double end;

    /* The page has a key for both while it is drawn; OPTIONS has them before. */
    ls_scr_adsb.enter();
    adsb_options_at("DISPLAY", "MAP ZOOM");
    fresh(); draw_pane(&ls_scr_adsb, PANES[1]);
    /* MAP ZOOM under FIT ALL: four steps either side of the fit. */
    const int fit = ls_map_zoom();
    LS_CHECK(level_holds(LS_TK_RIGHT, 12, read_zoom, &end));
    LS_EQ_INT((int)end, fit + LS_FOLLOW_BIAS_MAX);
    LS_CHECK(level_holds(LS_TK_LEFT, 20, read_zoom, &end));
    LS_EQ_INT((int)end, fit - LS_FOLLOW_BIAS_MAX);
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_ALL);

    /* FOLLOW in the same list. */
    picker_choose("FOLLOW", LS_FOLLOW_SELECTED);
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_SELECTED);
    LS_CHECK(ls_picker_active());
    picker_choose("FOLLOW", LS_FOLLOW_OFF);
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_OFF);

    /* MAP ZOOM by hand: the map's whole range, and no further. */
    picker_find("MAP ZOOM");
    LS_CHECK(level_holds(LS_TK_RIGHT, 30, read_zoom, &end));
    LS_EQ_INT((int)end, 22);
    LS_CHECK(level_holds(LS_TK_LEFT, 30, read_zoom, &end));
    LS_EQ_INT((int)end, 0);
    picker_choose("FOLLOW", LS_FOLLOW_ALL);
    LS_EQ_INT(adsb_map_follow(), LS_FOLLOW_ALL);

    /* VOICE > SPEAKER. */
    adsb_options_at("VOICE", "SPEAKER");
    LS_CHECK(level_holds(LS_TK_RIGHT, 30, read_speaker, &end));
    LS_EQ_INT((int)end, 100);
    LS_CHECK(level_holds(LS_TK_LEFT, 30, read_speaker, &end));
    LS_EQ_INT((int)end, 0);

    /* RECEIVER on the HackRF: its gain. */
    board_full();
    ls_rsel_set(LS_RSEL_ADSB, LS_RSEL_SDR_HACKRF);
    adsb_options_at("RECEIVER", "GAIN");
    LS_CHECK(level_holds(LS_TK_RIGHT, 80, read_gain, &end));
    LS_CHECK(level_holds(LS_TK_LEFT, 80, read_gain, &end));
    LS_EQ_INT((int)end, 0);

    /* And on the LR2021 with a Mode S session: the boost, 0 to 7. */
    ls_rsel_hw_t hw;
    memset(&hw, 0, sizeof(hw));
    for (int i = 0; i < LS_RSEL_RADIOS; i++) hw.present[i] = true;
    hw.lora_caps = LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_MODES_RX;
    hw.lora_lr20xx = true;
    hw.lora_name = "LR2021";
    lssim_rsel_board(&hw);
    ls_rsel_set(LS_RSEL_ADSB, LS_RSEL_LORA);
    ls_test_modes_session = true;
    adsb_options_at("RECEIVER", "BOOST");
    LS_CHECK(level_holds(LS_TK_RIGHT, 12, read_boost, &end));
    LS_EQ_INT((int)end, 7);
    LS_CHECK(level_holds(LS_TK_LEFT, 12, read_boost, &end));
    LS_EQ_INT((int)end, 0);

    ls_picker_close();
    ls_test_modes_session = false;
    ls_test_modes_tuning.boost = 7;
    lakeshark_adsb_set_gain(496);
    s_audio_vol = 60;
    map_zoom = 8;
    board_usual();
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

extern void ls_scr_rec_tools(void);

LS_CASE(rec_gps_source_delegates_without_claiming_an_sdr)
{
    LS_CHECK(ls_scr_rec.radio == NULL);
    ls_scr_rec.enter();
    /* U opens the list too. */
    LS_CHECK(ls_scr_rec.key(LS_TK_CHAR,'u'));
    LS_CHECK(ls_picker_active());
    picker_radio(LS_RSEL_GPS);
    ls_picker_key(LS_TK_ENTER,0);
    rec_gps_draws=rec_gps_keys=0;
    fresh();draw_pane(&ls_scr_rec,PANES[1]);
    LS_EQ_INT(1,rec_gps_draws);
    /* The GPS track had R; in REC it is T, and R is RADIO. */
    ls_scr_rec.key(LS_TK_CHAR,'t');
    LS_EQ_INT(1,rec_gps_keys);
    LS_CHECK(ls_scr_rec.key(LS_TK_CHAR,'r'));
    LS_CHECK(ls_picker_active());
    ls_picker_close();
    LS_EQ_INT(1,rec_gps_keys);
    ls_scr_rec.leave();
    ls_scr_rec_tools(); /* restore the shared fixture */
}

LS_CASE(rec_history_uses_elapsed_time_and_clears_missing_data)
{
    const rec_hub_status_t saved = s_rec;
    s_rec.receiver_streaming = true;
    s_rec.phase = REC_ARMED;
    s_rec.bytes_sec = 0;
    ls_shim_time_set(1000000);
    ls_scr_rec.enter();
    ls_scr_rec_tools();
    for (int i = 0; i < 11; i++) {
        fresh();
        draw_pane(&ls_scr_rec, PANES[1]);
        ls_shim_time_advance(320000);
    }
    LS_CHECK(find_row_text("3.2s ago") >= 0);
    LS_CHECK(find_row_text("Armed: waiting for trigger") >= 0);
    LS_CHECK(find_row_text("Waiting for receiver samples") >= 0);
    ls_shim_time_advance(3000000);
    fresh();
    draw_pane(&ls_scr_rec, PANES[1]);
    LS_CHECK(find_row_text("0.0s ago") >= 0);
    s_rec.receiver_streaming = false;
    fresh();
    draw_pane(&ls_scr_rec, PANES[1]);
    LS_CHECK(find_row_text("RX stopped: no live samples") >= 0);
    s_rec = saved;
    ls_scr_rec.enter();
    ls_scr_rec_tools();
}

/* The sampled level and trigger must remain visible under the BACK row and
   banner in the short landscape view. */
LS_CASE(rec_level_does_not_repaint_between_samples)
{
    const rec_hub_status_t saved = s_rec;
    static tui_cell before[W * H];
    for (int pane = 0; pane < 2; pane++) {
        s_rec.receiver_streaming = true;
        s_rec.phase = REC_IDLE;
        s_rec.mag_now = 35;
        s_rec.mag_thresh = 30;
        ls_shim_time_set(1000000);
        ls_scr_rec.enter();
        ls_scr_rec_tools();
        fresh();
        draw_pane(&ls_scr_rec, PANES[pane]);
        memcpy(before, g_back, sizeof(before));
        s_rec.mag_now = 70;
        s_rec.mag_thresh = 100;
        ls_shim_time_advance(10000);
        fresh();
        draw_pane(&ls_scr_rec, PANES[pane]);
        LS_CHECK_MSG(memcmp(before, g_back, sizeof(before)) == 0,
                     "live threshold repainted history before a sample was due");
        ls_shim_time_advance(320000);
        fresh();
        draw_pane(&ls_scr_rec, PANES[pane]);
        LS_CHECK_MSG(find_row_text("level 70  trigger 100") >= 0,
                     "%dx%d recorder lost the sampled level and trigger", PANES[pane].w, PANES[pane].h);
    }
    s_rec = saved;
    ls_scr_rec.enter();
    ls_scr_rec_tools();
}

LS_CASE(rec_level_preserves_colors_and_rescales_after_a_quiet_window)
{
    const rec_hub_status_t saved = s_rec;
    const tui_rect pane = PANES[1];
    s_rec.receiver_streaming = true;
    s_rec.phase = REC_IDLE;
    s_rec.mag_now = 35;
    s_rec.mag_thresh = 30;
    ls_shim_time_set(1000000);
    ls_scr_rec.enter();
    ls_scr_rec_tools();
    fresh();
    draw_pane(&ls_scr_rec, pane);
    const int x = pane.x + pane.w - 3;
    const int header = find_row_text("LEVEL");
    const int footer = find_row_text("level 35");
    int point_y = -1;
    for (int y = header + 1; y < footer; y++)
        if (g_back[y * W + x].attr == TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK))
            point_y = y;
    LS_CHECK(point_y >= 0);
    s_rec.mag_thresh = 50;
    ls_shim_time_advance(320000);
    fresh();
    draw_pane(&ls_scr_rec, pane);
    if (point_y >= 0) {
        LS_CHECK(g_back[point_y * W + x - 1].attr ==
                 TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        LS_CHECK(g_back[point_y * W + x].attr ==
                 TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }
    s_rec.mag_now = 200;
    ls_shim_time_advance(320000);
    fresh();
    draw_pane(&ls_scr_rec, pane);
    LS_CHECK(find_row_text("scale 0-256 raw") >= 0);
    s_rec.mag_now = 15;
    s_rec.mag_thresh = 8;
    for (int i = 0; i < 10; i++) {
        ls_shim_time_advance(320000);
        fresh();
        draw_pane(&ls_scr_rec, pane);
    }
    LS_CHECK(find_row_text("scale 0-256 raw") >= 0);
    for (int i = 0; i < 130; i++) {
        ls_shim_time_advance(320000);
        fresh();
        draw_pane(&ls_scr_rec, pane);
    }
    LS_CHECK(find_row_text("scale 0-64 raw") >= 0);
    s_rec.freq_hz++;
    ls_shim_time_advance(320000);
    fresh();
    draw_pane(&ls_scr_rec, pane);
    LS_CHECK(find_row_text("scale 0-64 raw") >= 0);
    s_rec = saved;
    ls_scr_rec.enter();
    ls_scr_rec_tools();
}

LS_CASE(drawing_twice_from_the_same_state_gives_the_same_grid)
{
    seed_health();
    /* Pager lists are static; the VFO deliberately animates retunes. */
    FM.mode = FM_MODE_POCSAG;
    static tui_cell first[W * H];
    for (int s = 0; s < N_SCREENS; s++)
        for (int p = 0; p < N_PANES; p++) {
            /* Settled first: a retune left by an earlier case spins the
               dial one step a frame, which is motion, not state. */
            for (int settle = 0; settle < 64; settle++) { fresh(); draw_pane(SCREENS[s], PANES[p]); }
            fresh();
            draw_pane(SCREENS[s], PANES[p]);
            memcpy(first, g_back, sizeof(first));

            fresh();
            draw_pane(SCREENS[s], PANES[p]);
            LS_CHECK_MSG(memcmp(first, g_back, sizeof(first)) == 0,
                         "%s is not idempotent on a %dx%d pane",
                         SCREENS[s]->name, PANES[p].w, PANES[p].h);
        }
}

LS_CASE(screens_pass_through_the_keys_they_do_not_own)
{
    /* A screen that swallows F1 breaks app switching from that screen, and
       nothing else in the system can tell. */
    static const ls_tk_t GLOBAL[] = {
        LS_TK_F1, LS_TK_F2, LS_TK_F5, LS_TK_F9, LS_TK_F10, LS_TK_F11,
    };
    for (int s = 0; s < N_SCREENS; s++) {
        if (!SCREENS[s]->key) continue;
        for (unsigned i = 0; i < sizeof(GLOBAL) / sizeof(GLOBAL[0]); i++) {
            LS_CHECK_MSG(!SCREENS[s]->key(GLOBAL[i], 0),
                         "%s consumed a global key", SCREENS[s]->name);
        }
    }
}

LS_CASE(every_key_is_survivable_on_every_pane)
{
    seed_health();

    for (int s = 0; s < N_SCREENS; s++) {
        if (!SCREENS[s]->key) continue;
        for (int k = LS_TK_NONE; k <= LS_TK_F11; k++) {
            SCREENS[s]->key((ls_tk_t)k, 'x');
            fresh();
            draw_pane(SCREENS[s], PANES[0]);
            LS_CHECK_MSG(escaped(PANES[0]) == 0,
                         "%s escaped after key %d", SCREENS[s]->name, k);
        }
    }
}

LS_CASE(settings_enter_cycles_a_value_and_wraps)
{
    /* Brightness is the one with a floor that is not zero: it wraps to 5 so a
       stray press cannot leave the panel unreadable. */
    ls_scr_settings.enter();
    ls_scr_settings.key(LS_TK_DOWN, 0);
    s_bright = 100;
    ls_scr_settings.key(LS_TK_ENTER, 0);
    LS_CHECK_MSG(s_bright >= 5, "brightness wrapped to %d", s_bright);

    int seen_low = 0;
    for (int i = 0; i < 40; i++) {
        ls_scr_settings.key(LS_TK_ENTER, 0);
        if (s_bright < 5) seen_low = 1;
    }
    LS_EQ_INT(0, seen_low);
}

LS_CASE(settings_selection_moves_and_stays_in_range)
{
    /* Walk far past both ends. An index that escapes shows up as a draw that
       reads a label off the end of the table. */
    for (int i = 0; i < 50; i++) ls_scr_settings.key(LS_TK_UP, 0);
    fresh();
    draw_pane(&ls_scr_settings, PANES[0]);
    LS_EQ_INT(0, escaped(PANES[0]));

    for (int i = 0; i < 50; i++) ls_scr_settings.key(LS_TK_DOWN, 0);
    fresh();
    draw_pane(&ls_scr_settings, PANES[0]);
    LS_EQ_INT(0, escaped(PANES[0]));
}

static bool find_text(const char *text, int *col, int *row)
{
    const int n = (int)strlen(text);
    for (int y = 0; y < H; y++)
        for (int x = 0; x + n <= W; x++) {
            int k = 0;
            while (k < n && g_back[y * W + x + k].ch == text[k]) k++;
            if (k == n) { *col = x; *row = y; return true; }
        }
    return false;
}



extern void lssim_field_pager(uint32_t rx, uint32_t pages);

/* The value of a label/value pair in a combined panel sits one cell after
   its label, the way P25's DECODE / SIGNAL draws them. */
static bool pair_value(const char *label, char *out, int n)
{
    int x, y;
    if (!find_text(label, &x, &y)) return false;
    x += (int)strlen(label) + 1;
    while (x < W && (g_back[y * W + x].ch == ' ' || g_back[y * W + x].ch == '#')) x++;
    int i = 0;
    while (x < W && i < n - 1) {
        char ch = (char)g_back[y * W + x++].ch;
        if (ch == ' ' || ch == '#') break;
        out[i++] = ch;
    }
    out[i] = 0;
    return i > 0;
}
/* Compact VFO controls align their value immediately after the label. */
/* Sideways the levels are names over their values, one of them with the
   slider: a tap on the name gives it that. */
static bool level_strip(const char *label, int *x, int *y)
{
    if (!find_text(label, x, y) || *y + 1 >= H) return false;
    for (int c = *x; c < *x + (int)strlen(label); c++) {
        if (g_back[*y * W + c + (int)strlen(label)].ch == '[') return false;
        if (g_back[(*y + 1) * W + c].ch >= '0' && g_back[(*y + 1) * W + c].ch <= '9') return true;
    }
    return false;
}
/* Sideways one slider serves all the levels: hand it to this one. */
extern bool ls_scr_fm_control_rect(int card, int part, int *x, int *y, int *w, int *h);
static void fm_light(int card, const char *label, tui_rect pane)
{
    int x, y;
    if (ls_scr_fm_control_rect(card, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL)) return;
    LS_CHECK_MSG(level_strip(label, &x, &y) && ls_scr_fm.touch(x, y), "%s cannot be lit", label);
    fresh();
    draw_pane(&ls_scr_fm, pane);
}
/* The cell its sign is painted on, inside the key the page reports. */
static bool stepper_key(int card, int part, char sign, int *tx, int *ty)
{
    int x, y, w, h;
    if (!ls_scr_fm_control_rect(card, part, &x, &y, &w, &h)) return false;
    for (*ty = y; *ty < y + h; ++*ty)
        for (*tx = x; *tx < x + w; ++*tx)
            if (g_back[*ty * W + *tx].ch == (unsigned char)sign) return true;
    return false;
}
static bool stepper_value(const char *label, char *out, int n)
{
    int x, y;
    if (!find_text(label, &x, &y)) return false;
    int c = x + (int)strlen(label) + 1;
    /* Upright the value is bracketed two rows under its label. */
    if (y + 2 < H && g_back[(y + 2) * W + x].ch == '[') { y += 2; c = x + 1; }
    else if (level_strip(label, &x, &y)) { y += 1; c = x; }
    while (c < s_grid_cols && !((g_back[y * W + c].ch >= '0' && g_back[y * W + c].ch <= '9') ||
                                g_back[y * W + c].ch == '-' || g_back[y * W + c].ch == '.')) c++;
    int len = 0;
    while (c < s_grid_cols && len < n - 1) {
        const char ch = (char)g_back[y * W + c++].ch;
        if ((ch >= '0' && ch <= '9') || ch == '.' || ch == '%' || ch == '-')
            out[len++] = ch;
        else break;
    }
    out[len] = 0;
    return len > 0;
}
static bool keypad_char_after_header(char ch, const char *header, tui_rect pane,
                                    int *tx, int *ty)
{
    int hx, hy;
    if (!find_text(header, &hx, &hy)) return false;
    for (int row = hy + 2; row < pane.y + pane.h && row < H; row++)
        for (int col = pane.x; col < pane.x + pane.w && col < s_grid_cols; col++)
            if (g_back[row * W + col].ch == (unsigned char)ch) {
                *tx = col; *ty = row; return true;
            }
    return false;
}
static bool is_digit_cell(char c) { return c >= '0' && c <= '9'; }

static int count_char(char c)
{
    int n = 0;
    for (int i = 0; i < W * H; i++) if (g_back[i].ch == (unsigned char)c) n++;
    return n;
}

static void fm_page_drawn(fm_mode_t mode, int page, tui_rect pane)
{
    FM.mode = mode;
    ls_scr_fm.enter();
    ls_scr_fm_show_page(page);
    fresh();
    draw_pane(&ls_scr_fm, pane);
}

LS_CASE(fm_vfo_shows_squelch_and_signal_only_in_the_modes_that_have_them)
{
    seed_fm();
    FM.squelch_tenths = 30;
    FM.noise = 0.2f;                 /* what NFM last wrote */
    FM.iq_level = 0.05f;
    char v[8];

    /* NFM gates on quieting, in percent. The squelch is drawn once, in the
       SQUELCH stepper that sets it; the panel carries the carrier and the
       gate mark under the level bar. */
    fm_page_drawn(FM_MODE_LISTEN, 0, PANES[1]);
    LS_CHECK(stepper_value("SQUELCH", v, 8));
    LS_CHECK_MSG(!strcmp(v, "30%"), "NFM squelch reads '%s'", v);
    LS_CHECK(pair_value("CARRIER", v, 5));
    LS_CHECK_MSG(!strncmp(v, "OPEN", 4), "NFM carrier reads '%s'", v);
    LS_CHECK(count_char('^') >= 1);

    /* AM runs the HF demodulator at every frequency now, and its squelch
       opens at a level on the dB meter: 30 is -83 dBFS. */
    fm_page_drawn(FM_MODE_AM, 0, PANES[1]);
    LS_CHECK(stepper_value("SQUELCH", v, 8));
    LS_CHECK_MSG(!strcmp(v, "-83"), "AM squelch reads '%s'", v);
    LS_CHECK(count_char('^') >= 1);

    /* These modes have no voice path selected. */
    const fm_mode_t quiet[] = {FM_MODE_POCSAG, FM_MODE_FLEX, FM_MODE_SAME, FM_MODE_APRS};
    for (unsigned i = 0; i < sizeof(quiet) / sizeof(quiet[0]); i++) {
        int x, y;
        FM.squelch_open = true;
        FM.noise = 0.2f;
        fm_page_drawn(quiet[i], 0, PANES[1]);
        LS_CHECK_MSG(!find_text("SQUELCH", &x, &y), "mode %d has a squelch card", (int)quiet[i]);
        LS_CHECK_MSG(find_text("GAIN dB", &x, &y), "mode %d has no gain card", (int)quiet[i]);
        LS_CHECK(pair_value("CARRIER", v, 8));
        LS_CHECK_MSG(!strcmp(v, "PRESENT"), "mode %d carrier reads '%s'", (int)quiet[i], v);
        LS_CHECK(pair_value("SIG", v, 8) && strcmp(v, "--"));
        LS_CHECK_MSG(find_text(" 80%", &x, &y), "mode %d meter is not at 80%%", (int)quiet[i]);
        LS_EQ_INT(0, count_char('^'));
        /* Hiss: no carrier, said as a word, not as a blank. */
        FM.noise = 0.97f;
        fm_page_drawn(quiet[i], 0, PANES[1]);
        LS_CHECK(pair_value("CARRIER", v, 8));
        LS_CHECK_MSG(!strcmp(v, "none"), "mode %d carrier on hiss reads '%s'", (int)quiet[i], v);
    }
    /* ACARS is an AM channel with no squelch: its meter is the carrier level
       and the readout says nothing is gated. */
    {
        int x, y;
        FM.noise = 0.2f;
        fm_page_drawn(FM_MODE_ACARS, 0, PANES[1]);
        LS_CHECK(find_text("GAIN dB", &x, &y));
        LS_CHECK(!find_text("CARRIER", &x, &y));
        LS_CHECK(pair_value("SQUELCH", v, 8));
        LS_CHECK_MSG(!strcmp(v, "NONE"), "ACARS readout says SQUELCH '%s'", v);
        LS_CHECK_MSG(find_text(" 50%", &x, &y), "ACARS meter is not the carrier level");
        LS_EQ_INT(0, count_char('^'));
    }
}

/* LANDSCAPE HAS THE BIG FIGURES TOO.

   Portrait's glass draws the frequency in block figures five rows tall.
   Landscape's had only a line of type: its glass was eight rows, and the
   figures wanted a blank row over them and the meter's row under them. At the
   board's landscape grids (118x31 on the SX1262 board, 115x30 on the TFT, and
   a taller one) the glass now carries the figures with the meter under them,
   and the deck keeps its three cards with three-row keys. */
extern bool ls_scr_fm_control_rect(int card, int part, int *x, int *y, int *w, int *h);

static int figure_rows(tui_rect pane, int *first)
{
    int rows = 0;
    *first = -1;
    for (int y = pane.y; y < pane.y + pane.h; ++y) {
        int lit = 0;
        for (int x = pane.x; x < pane.x + pane.w * 2 / 3; ++x)
            if (g_back[y * W + x].ch == LS_TUI_SHADE_FULL) lit++;
        if (lit >= 6) { if (*first < 0) *first = y; rows++; }
    }
    return rows;
}

LS_CASE(fm_landscape_glass_draws_the_frequency_in_block_figures)
{
    static const struct { int cols, rows; } GRID[] = { {118, 31}, {115, 30}, {130, 37} };
    for (unsigned g = 0; g < sizeof(GRID) / sizeof(GRID[0]); ++g) {
        for (int nfm = 0; nfm < 2; ++nfm) {
            seed_fm();
            FM.freq_hz = 103300000u;
            FM.noise = 0.07f;
            FM.squelch_tenths = 30;
            /* The pane an app gets: under the title and F-key rows, over the hint. */
            const tui_rect pane = {0, 2, GRID[g].cols, GRID[g].rows - 3};
            fm_page_drawn(nfm ? FM_MODE_LISTEN : FM_MODE_WFM, 0, pane);
            int first, x, y, sx, sy;
            const int rows = figure_rows(pane, &first);
            LS_CHECK_MSG(rows >= 5, "%dx%d %s: %d rows of figures", GRID[g].cols, GRID[g].rows,
                         nfm ? "NFM" : "WFM", rows);
            LS_CHECK(find_text("MHz", &x, &y));
            LS_CHECK_MSG(y > first && y < first + 5, "MHz on row %d, figures from %d", y, first);
            /* The meter is under the figures, and NFM keeps its gate where
               the glass has the row: the TFT's thirty rows leave it to the
               SQUELCH card and the CARRIER word. */
            LS_CHECK(find_text("SIG", &sx, &sy));
            LS_CHECK_MSG(sy >= first + 5, "meter on row %d inside the figures from %d", sy, first);
            if (nfm && GRID[g].rows >= 31)
                LS_CHECK_MSG(count_char('^') >= 1, "%dx%d NFM lost its gate", GRID[g].cols, GRID[g].rows);
            /* The deck: TUNE, and the levels with one slider. */
            LS_CHECK(find_text("TUNE", &x, &y));
            LS_CHECK(find_text("VOLUME", &x, &y) && find_text("GAIN dB", &x, &y));
            int sliders = 0;
            for (int card = 0; card < 3; ++card) {
                int bx, by, bw, bh;
                if (!ls_scr_fm_control_rect(card, LS_RADIO_PART_BAR, &bx, &by, &bw, &bh)) continue;
                sliders++;
                LS_CHECK_MSG(bw >= 36, "%dx%d slider is %d wide", GRID[g].cols, GRID[g].rows, bw);
            }
            LS_EQ_INT(sliders, 1);
            ls_scr_fm.leave();
        }
    }
}

LS_CASE(fm_wfm_with_iq_flowing_reads_a_live_meter_and_a_carrier)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        seed_fm();
        FM.freq_hz = FM_FREQ_WFM;
        FM.squelch_tenths = 30;
        FM.squelch_open = true;
        FM.iq_bytes_sec = 466944;
        FM.noise = 0.07f;
        char v[12];
        int x, y;
        for (int frame = 0; frame < 4; ++frame) fm_page_drawn(FM_MODE_WFM, 0, PANES[orientation]);
        LS_CHECK(pair_value("CARRIER", v, sizeof(v)));
        LS_CHECK_MSG(!strncmp(v, "OPEN", 4), "orientation %d carrier reads '%s'", orientation, v);
        LS_CHECK(pair_value("SIG", v, sizeof(v)));
        LS_CHECK_MSG(strcmp(v, "--"), "orientation %d meter is blank", orientation);
        LS_CHECK_MSG(find_text(" 93%", &x, &y), "orientation %d meter does not read 93%%", orientation);
        LS_CHECK(find_text("SQUELCH", &x, &y));
        LS_CHECK(find_text("30% OPEN", &x, &y));
        /* Keep the noise unchanged. The card must follow the worker. */
        FM.squelch_open = false;
        fm_page_drawn(FM_MODE_WFM, 0, PANES[orientation]);
        LS_CHECK(find_text("30% SHUT", &x, &y));
        FM.noise = 0.96f;
        fm_page_drawn(FM_MODE_WFM, 0, PANES[orientation]);
        LS_CHECK(pair_value("CARRIER", v, sizeof(v)));
        LS_CHECK_MSG(!strncmp(v, "SHUT", 4), "orientation %d carrier on hiss reads '%s'", orientation, v);
        LS_CHECK(find_text("  4%", &x, &y));
        ls_scr_fm.leave();
    }
}

/* The VFO page: TUNE is a button in the bar like its neighbours, and
   VOLUME, GAIN and SQUELCH are steppers with their value drawn once, inside
   them. Left third down, right third up, the value in the middle opens exact
   entry. Both postures, by touch alone. */
LS_CASE(fm_vfo_steppers_and_keyboard_toggle_answer_touch_in_both_postures)
{
    ls_action_register("fm.sql", "f", LS_CAP_TUNE, fm_test_sql, "squelch");
    ls_value_publish("fm.sql", "%", fm_test_sql_value);
    for (int orientation = 0; orientation < 2; ++orientation) {
        FM.squelch_tenths = 40;
        int x, y, w, h, minus_x = -1, minus_y = -1, plus_x = -1, plus_y = -1;
        fm_page_drawn(FM_MODE_LISTEN, 0, PANES[orientation]);
        /* The squelch is not repeated in the bar above or in the panel: the
           only other place is the name on its line in the level history. */
        int mx, my;
        LS_CHECK(find_text("SIG", &mx, &my));
        if (find_text("SQL 40%", &x, &y))
            LS_CHECK_MSG(y > my + 1, "the squelch value is repeated on row %d", y);
        LS_CHECK(find_text("SQUELCH", &x, &y));
        fm_light(2, "SQUELCH", PANES[orientation]);
        LS_CHECK(stepper_key(2, LS_RADIO_PART_DOWN, '-', &minus_x, &minus_y));
        LS_CHECK(stepper_key(2, LS_RADIO_PART_UP, '+', &plus_x, &plus_y));

        s_sql_calls = 0; s_sql_seen = -1.0f;
        LS_CHECK(ls_scr_fm.touch(minus_x, minus_y));
        LS_EQ_INT(1, s_sql_calls);
        LS_CHECK_MSG(s_sql_seen < 40.0f, "minus asked for %.1f", (double)s_sql_seen);
        LS_CHECK(ls_scr_fm.touch(plus_x, plus_y));
        LS_EQ_INT(2, s_sql_calls);
        LS_CHECK_MSG(s_sql_seen > 40.0f, "plus asked for %.1f", (double)s_sql_seen);
        /* Hit the painted value, not the spacing before its aligned column. */
        LS_CHECK(ls_scr_fm_control_rect(2, LS_RADIO_PART_VALUE, &x, &y, &w, &h));
        LS_CHECK(ls_scr_fm.touch(x, y));
        LS_CHECK(ls_numpad_active());
        ls_numpad_close();

        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("KEYBOARD", &x, &y) || find_text("KEYPAD", &x, &y));
        LS_CHECK(ls_scr_fm.touch(x, y));
        LS_CHECK(!ls_numpad_active());
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("FREQUENCY / MHz", &x, &y));
        LS_CHECK(find_text("CANCEL", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(!find_text("FREQUENCY / MHz", &x, &y));
        ls_scr_fm.leave();
    }
}

static ls_act_status_t fm_test_volume_action(const ls_args_t *args, ls_val_t *out)
{
    if (!args || args->n != 1 || args->v[0].kind != LS_VAL_INT) return LS_ACT_BADARG;
    audio_volume_set(args->v[0].i);
    if (out) { out->kind = LS_VAL_INT; out->i = audio_volume_get(); }
    return LS_ACT_OK;
}

LS_CASE(fm_vfo_volume_bar_is_a_slider_and_paint_is_read_only)
{
    LS_CHECK(ls_action_register("audio.volume", "i", LS_CAP_TUNE,
                                fm_test_volume_action, "test volume"));
    for (int orientation = 0; orientation < 2; ++orientation) {
        const tui_rect pane = PANES[orientation];
        s_audio_vol = 25;
        s_audio_vol_calls = 0;
        fm_page_drawn(FM_MODE_LISTEN, 0, pane);

        int x, y, w, h;
        fm_light(0, "VOLUME", pane);
        LS_CHECK(find_text("25%", &x, &y));
        LS_CHECK(ls_scr_fm_control_rect(0, LS_RADIO_PART_BAR, &x, &y, &w, &h));
        /* A tap on the bar sets the volume where it lands, at once, and
           never opens an editor. Painting afterwards must not apply again. */
        LS_CHECK(ls_scr_fm.touch(x + w * 3 / 4, y + h / 2));
        LS_CHECK(!ls_numpad_active());
        LS_EQ_INT(s_audio_vol_calls, 1);
        const int tapped_volume = audio_volume_get();
        LS_CHECK_MSG(tapped_volume != 25, "bar tap left volume at %d", tapped_volume);
        for (int frame = 0; frame < 3; ++frame) {
            fresh(); draw_pane(&ls_scr_fm, pane);
            LS_EQ_INT(s_audio_vol_calls, 1);
            LS_EQ_INT(audio_volume_get(), tapped_volume);
        }

        /* Only the value opens exact entry. Cancelling it leaves
           the volume alone. */
        char now_text[8];
        snprintf(now_text, sizeof(now_text), "%d%%", audio_volume_get());
        LS_CHECK(find_text(now_text, &x, &y));
        LS_CHECK(ls_scr_fm.touch(x, y));
        LS_CHECK(ls_numpad_active());
        LS_EQ_INT(s_audio_vol_calls, 1);
        ls_numpad_close();
        ls_scr_fm.leave();
    }
    s_audio_vol = 60;
}

LS_CASE(fm_radio_panel_volume_key_reaches_the_audio_volume_action)
{
    LS_CHECK(ls_action_register("audio.volume", "i", LS_CAP_TUNE,
                                fm_test_volume_action, "test volume"));
    s_audio_vol = 25;
    s_audio_vol_calls = 0;
    fm_page_drawn(FM_MODE_LISTEN, 0, PANES[1]);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '0'));
    fresh(); draw_pane(&ls_scr_fm, PANES[1]);

    int x, y, w, h;
    LS_CHECK(ls_radio_panel_control_rect(0, LS_RADIO_PART_UP, &x, &y, &w, &h));
    LS_CHECK_MSG(ls_scr_fm.touch(x + w / 2, y + h / 2), "FM panel volume key was not handled");
    LS_EQ_INT(s_audio_vol_calls, 1);
    LS_EQ_INT(audio_volume_get(), 30);
    ls_scr_fm.leave();
    s_audio_vol = 60;
}

/* -------------------------------------------- dragging a slider's bar -- */

void rec_watch_sim_finger(bool down, int sc, int sr, int c, int r);

static ls_act_status_t fm_test_sql_moves(const ls_args_t *args, ls_val_t *out)
{
    const ls_act_status_t st = fm_test_sql(args, out);
    if (st == LS_ACT_OK) FM.squelch_tenths = (int)(s_sql_seen + 0.5f);
    return st;
}

/* Card i of FM's deck - VOLUME, GAIN, SQUELCH - as the radio has it now, in
   its setter's units; how often it was stored; and how often a dragging
   finger moved it without storing. Squelch is never stored, so its moves are
   its own setter's calls. */
static double fm_card_now(int i)
{
    return i == 0 ? audio_volume_get() : i == 1 ? FM.gain_tenths / 10.0 : FM.squelch_tenths;
}
static int fm_card_saves(int i) { return i == 0 ? s_audio_vol_calls : i == 1 ? s_fm_gain_saves : 0; }
static int fm_card_moves(int i)
{
    return i == 0 ? s_audio_previews : i == 1 ? s_fm_gain_live_calls : s_sql_calls;
}
static void fm_card_text(int i, char *out, size_t n)
{
    if (i == 0) snprintf(out, n, "%d%%", audio_volume_get());
    else if (i == 1) snprintf(out, n, "%d.%d", FM.gain_tenths / 10, FM.gain_tenths % 10);
    else snprintf(out, n, "%d%%", FM.squelch_tenths);
}
static void fm_frame(tui_rect pane) { fresh(); draw_pane(&ls_scr_fm, pane); }

static void fm_drag_fixture(void)
{
    LS_CHECK(ls_action_register("audio.volume", "i", LS_CAP_TUNE,
                                fm_test_volume_action, "test volume"));
    LS_CHECK(ls_action_register("fm.sql", "f", LS_CAP_TUNE, fm_test_sql_moves, "test squelch"));
    seed_fm();
    FM.gain_tenths = 50;
    FM.squelch_tenths = 5;
    s_audio_vol = 5;
    s_vol = 5;
    s_audio_vol_calls = s_audio_previews = 0;
    s_fm_gain_saves = s_fm_gain_live_calls = s_sql_calls = 0;
}

/* THE BAR FOLLOWS THE FINGER. A finger that goes down on a card's bar and
   moves along it sets the value from the column under it on every frame -
   the speaker or the receiver hears it at once - and the value is stored
   once, when it lifts, not once a frame. The lift, which the glass reports
   as a tap on the cell it went down on when the finger moved less than its
   slop, must not put the value back; and the VFO page under the deck stays
   where it was: nothing opens, nothing moves. Both postures, every card:
   upright two stand a fingertip apart, and FLEX has the gain for its second. */
LS_CASE(fm_vfo_bars_follow_a_dragging_finger_and_save_once_when_it_lifts)
{
    static const char *const NAME[3] = { "VOLUME", "GAIN dB", "SQUELCH" };
    static const double TOP[3] = { 100.0, 49.6, 100.0 };
    for (int orientation = 0; orientation < 2; ++orientation) {
        const tui_rect pane = PANES[orientation];
        for (int i = 0; i < 3; ++i) {
            fm_drag_fixture();
            fm_page_drawn(orientation && i == 1 ? FM_MODE_FLEX : i == 2 ? FM_MODE_WFM : FM_MODE_LISTEN, 0, pane);
            int x, y, w, h;
            fm_light(i, NAME[i], pane);
            LS_CHECK(ls_scr_fm_control_rect(i, LS_RADIO_PART_BAR, &x, &y, &w, &h));
            if (w < 8) { LS_CHECK_MSG(false, "%s bar is %d wide", NAME[i], w); continue; }
            const int row = y + h / 2, start = x + 1;

            /* Down near the left end: a finger that has not moved is still
               a tap in the making, so nothing happens yet. */
            rec_watch_sim_finger(true, start, row, start, row);
            fm_frame(pane);
            LS_EQ_INT(fm_card_moves(i), 0);

            /* Four moves to the right end, a frame each. */
            double last = fm_card_now(i);
            for (int k = 1; k <= 4; ++k) {
                rec_watch_sim_finger(true, start, row, start + (w - 2) * k / 4, row);
                fm_frame(pane);
                const double now = fm_card_now(i);
                LS_CHECK_MSG(now > last, "%s %s: move %d left it at %.1f (was %.1f)",
                             orientation ? "portrait" : "landscape", NAME[i], k, now, last);
                last = now;
                LS_EQ_INT(fm_card_moves(i), k);
                LS_EQ_INT(fm_card_saves(i), 0);
                LS_CHECK(!ls_numpad_active());
            }
            LS_CHECK_MSG(fabs(last - TOP[i]) < 0.05, "%s at the right end is %.1f", NAME[i], last);
            if (i == 0) LS_EQ_INT(settings_get_volume(), 5);   /* the store never heard */

            /* Back to the middle with the thumb drifted off the row: once it
               has the bar, only the column counts. */
            rec_watch_sim_finger(true, start, row, x + w / 2, row - 3);
            fm_frame(pane);
            const double middle = fm_card_now(i);
            LS_CHECK_MSG(middle > TOP[i] * 0.3 && middle < TOP[i] * 0.7,
                         "%s in the middle is %.1f", NAME[i], middle);
            LS_EQ_INT(fm_card_saves(i), 0);
            char want[16], seen[16];
            fm_card_text(i, want, sizeof(want));
            LS_CHECK(stepper_value(NAME[i], seen, sizeof(seen)));
            LS_CHECK_MSG(!strcmp(seen, want), "%s card reads %s, the radio has %s", NAME[i], seen, want);

            /* The lift, as the glass reports a short drag: a tap where it
               went down, before the frame that sees the finger gone. */
            LS_CHECK(ls_scr_fm.touch(start, row));
            LS_CHECK_MSG(fm_card_now(i) == middle, "the lift's tap moved %s to %.1f",
                         NAME[i], fm_card_now(i));
            rec_watch_sim_finger(false, 0, 0, 0, 0);
            fm_frame(pane);

            /* One store, of where it let go; squelch is never stored. */
            LS_EQ_INT(fm_card_saves(i), i == 2 ? 0 : 1);
            LS_CHECK(fm_card_now(i) == middle);
            if (i == 0) LS_EQ_INT(settings_get_volume(), (int)middle);
            if (i == 1) LS_CHECK(fabs(s_fm_gain_saved - middle) < 0.05);
            fm_frame(pane);
            LS_EQ_INT(fm_card_saves(i), i == 2 ? 0 : 1);

            /* Same page, same deck, nothing opened. */
            int x2, y2;
            LS_CHECK(ls_scr_fm_control_rect(i, LS_RADIO_PART_BAR, &x2, &y2, NULL, NULL));
            LS_EQ_INT(x2, x);
            LS_EQ_INT(y2, y);
            LS_CHECK(!ls_numpad_active());
            LS_CHECK(find_text(NAME[i], &x2, &y2));
            ls_shim_time_advance(300000);   /* past the lift's window */
            ls_scr_fm.leave();
        }
    }
    s_audio_vol = 60;
}

/* Sideways one slider serves the three levels: a tap on a name gives it that
   level, and so does a level moved from elsewhere. With the keyboard on, what
   it has keys for is not drawn, and the page follows while it is open. */
LS_CASE(fm_sideways_one_slider_and_the_keyboard_takes_its_keys_off_the_glass)
{
    extern void ls_shim_keypad(int present);
    const tui_rect pane = PANES[0];
    int x, y, w, h, bx, by, bw;
    ls_shim_keypad(0);
    fm_drag_fixture();
    fm_page_drawn(FM_MODE_LISTEN, 0, pane);
    fm_light(1, "GAIN dB", pane);
    LS_CHECK(ls_scr_fm_control_rect(1, LS_RADIO_PART_BAR, &x, &y, &w, &h));
    LS_CHECK_MSG(w >= 40 && h >= 4, "the slider is %dx%d", w, h);
    LS_CHECK(ls_scr_fm_control_rect(1, LS_RADIO_PART_UP, &bx, &by, &bw, &h));
    LS_CHECK_MSG(bw <= 8, "+ is %d wide", bw);
    LS_CHECK(!ls_scr_fm_control_rect(0, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL));
    s_audio_vol = 40;                       /* the volume moved from elsewhere */
    fm_frame(pane);
    LS_CHECK(ls_scr_fm_control_rect(0, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL));
    LS_CHECK(find_text("KEYBOARD", &x, &y) && find_text("TUNE", &x, &y));

    ls_shim_keypad(1);
    fm_frame(pane);
    LS_CHECK(!ls_scr_fm_control_rect(0, LS_RADIO_PART_UP, NULL, NULL, NULL, NULL));
    LS_CHECK(ls_scr_fm_control_rect(0, LS_RADIO_PART_BAR, NULL, &y, NULL, &h));
    LS_CHECK_MSG(h == 2 && y + h == pane.y + pane.h - 1, "levels above the handle on rows %d to %d", y, y + h);
    LS_CHECK(find_text("============",&x,&y));
    LS_CHECK(!find_text("KEYBOARD", &x, &y) && !find_text("TUNE", &x, &y));

    ls_shim_keypad(0);
    fm_frame(pane);
    LS_CHECK(find_text("KEYBOARD", &x, &y) && find_text("TUNE", &x, &y));
    LS_CHECK(ls_scr_fm_control_rect(0, LS_RADIO_PART_UP, NULL, NULL, NULL, NULL));
    ls_scr_fm.leave();
    ls_shim_keypad(-1);
    s_audio_vol = 60;
}

/* The desk draws FM's deck as one-row sliders. They are sliders there too:
   a tap on the travel sets the value (the card says it can), and a finger
   dragged along it carries the value and stores it once, at the lift. */
LS_CASE(fm_desk_sliders_take_a_tap_and_follow_a_drag)
{
    ls_tui_set_compact(true);
    fm_drag_fixture();
    fm_page_drawn(FM_MODE_LISTEN, 0, PANES[0]);
    int x, y, w, h;
    LS_CHECK_MSG(ls_scr_fm_control_rect(0, LS_RADIO_PART_BAR, &x, &y, &w, &h),
                 "the desk's VOLUME slider has no travel to press");
    if (w >= 8) {
        LS_CHECK(ls_scr_fm.touch(x + w - 1, y));
        LS_EQ_INT(audio_volume_get(), 100);
        LS_EQ_INT(s_audio_vol_calls, 1);
        fm_frame(PANES[0]);
        ls_shim_time_advance(300000);
        rec_watch_sim_finger(true, x + w - 1, y, x + w - 1, y);
        fm_frame(PANES[0]);
        rec_watch_sim_finger(true, x + w - 1, y, x, y);
        fm_frame(PANES[0]);
        LS_EQ_INT(audio_volume_get(), 0);
        rec_watch_sim_finger(true, x + w - 1, y, x + w / 2, y);
        fm_frame(PANES[0]);
        const int middle = audio_volume_get();
        LS_CHECK_MSG(middle > 35 && middle < 65, "the middle of the desk slider is %d", middle);
        LS_EQ_INT(s_audio_previews, 2);
        LS_EQ_INT(s_audio_vol_calls, 1);
        rec_watch_sim_finger(false, 0, 0, 0, 0);
        fm_frame(PANES[0]);
        LS_EQ_INT(s_audio_vol_calls, 2);
        LS_EQ_INT(settings_get_volume(), middle);
    }
    ls_shim_time_advance(300000);
    ls_scr_fm.leave();
    ls_tui_set_compact(false);
    s_audio_vol = 60;
}

/* A finger that goes down anywhere but a bar never moves one, however it is
   dragged across the deck: here from VOLUME's minus key along the bar, and
   from the glass above down onto it. */
LS_CASE(fm_a_drag_that_starts_off_the_bar_moves_no_bar)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        const tui_rect pane = PANES[orientation];
        fm_drag_fixture();
        s_audio_vol = 40;
        fm_page_drawn(FM_MODE_LISTEN, 0, pane);
        int x, y, w, h, kx, ky, kw, kh;
        fm_light(0, "VOLUME", pane);
        LS_CHECK(ls_scr_fm_control_rect(0, LS_RADIO_PART_BAR, &x, &y, &w, &h));
        LS_CHECK(ls_scr_fm_control_rect(0, LS_RADIO_PART_DOWN, &kx, &ky, &kw, &kh));
        const int from[2][2] = { { kx + kw / 2, ky + kh / 2 }, { x + w / 2, y - 4 } };
        for (int f = 0; f < 2; ++f) {
            rec_watch_sim_finger(true, from[f][0], from[f][1], from[f][0], from[f][1]);
            fm_frame(pane);
            for (int k = 0; k <= 4; ++k) {
                rec_watch_sim_finger(true, from[f][0], from[f][1], x + w - 1 - (w - 1) * k / 4, y + h / 2);
                fm_frame(pane);
            }
            rec_watch_sim_finger(false, 0, 0, 0, 0);
            fm_frame(pane);
            LS_EQ_INT(s_audio_previews, 0);
            LS_EQ_INT(s_audio_vol_calls, 0);
            LS_EQ_INT(audio_volume_get(), 40);
        }
        ls_scr_fm.leave();
    }
    s_audio_vol = 60;
}

/* The scanner's deck (ls_radio_panel) is the same slider on FM's scan page:
   VOLUME is heard as it moves and stored once; HANG, which has nothing to
   hear, shows the finger's value on its card and is set once, at the lift. */
LS_CASE(fm_scanner_deck_bars_follow_a_drag_and_set_once_when_it_lifts)
{
    fm_drag_fixture();
    s_audio_vol = 20;
    scan_engine_set_hang_ms(2000);
    fm_page_drawn(FM_MODE_LISTEN, 0, PANES[1]);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '0'));
    fm_frame(PANES[1]);
    int x, y, w, h;
    LS_CHECK(ls_radio_panel_control_rect(0, LS_RADIO_PART_BAR, &x, &y, &w, &h));
    rec_watch_sim_finger(true, x, y, x, y);
    fm_frame(PANES[1]);
    for (int k = 1; k <= 4; ++k) {
        rec_watch_sim_finger(true, x, y, x + (w - 1) * k / 4, y);
        fm_frame(PANES[1]);
        LS_EQ_INT(s_audio_previews, k);
        LS_EQ_INT(s_audio_vol_calls, 0);
        LS_CHECK(abs(audio_volume_get() - 25 * k) <= 2);       /* a column is two or three percent */
    }
    LS_CHECK(find_text("[100%]", &x, &y));
    rec_watch_sim_finger(false, 0, 0, 0, 0);
    fm_frame(PANES[1]);
    LS_EQ_INT(s_audio_vol_calls, 1);
    LS_EQ_INT(settings_get_volume(), 100);
    ls_shim_time_advance(300000);

    /* HANG, sideways under the one slider: its value follows, the scanner is
       set once the finger lets go. Upright it is in SETUP. */
    const tui_rect wide = {1, 2, 113, 29};
    LS_CHECK(!ls_radio_panel_control_rect(2, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL));
    fm_frame(wide);
    LS_CHECK(find_text("HANG", &x, &y));
    LS_CHECK(ls_scr_fm.touch(x + 1, y));
    fm_frame(wide);
    int hang = -1;
    for (int slot = 0; slot < 4 && hang < 0; ++slot) {
        if (ls_radio_panel_control_rect(slot, LS_RADIO_PART_BAR, &x, &y, &w, &h)) hang = slot;
    }
    LS_EQ_INT(hang, 2);
    if (hang == 2) {
        rec_watch_sim_finger(true, x, y, x, y);
        fm_frame(wide);
        rec_watch_sim_finger(true, x, y, x + w - 1, y);
        fm_frame(wide);
        LS_EQ_INT(scan_engine_get_hang_ms(), 2000);
        int lx, ly;
        LS_CHECK_MSG(find_text("30.0s", &lx, &ly), "HANG does not show the finger's value");
        rec_watch_sim_finger(false, 0, 0, 0, 0);
        fm_frame(wide);
        LS_EQ_INT(scan_engine_get_hang_ms(), 30000);
    }
    ls_shim_time_advance(300000);
    scan_engine_set_hang_ms(2000);
    ls_scr_fm.leave();
    s_audio_vol = 60;
}

LS_CASE(fm_level_history_has_a_clock_under_it_and_a_squelch_line)
{
    /* The history is there from a small font on: the levels come first. */
    const tui_rect pane = {1, 2, 57, 82};
    fm_page_drawn(FM_MODE_LISTEN, 0, pane);
    int ax, ay, nx, ny, sx, sy;
    LS_CHECK(find_text("2 min ago", &ax, &ay));
    LS_CHECK(find_text(" now", &nx, &ny));
    LS_EQ_INT(ay, ny);
    LS_CHECK(find_text("SIG", &sx, &sy));
    LS_CHECK_MSG(sy < ay, "the meter at row %d should be over the history at row %d", sy, ay);
    bool line = false;
    for (int row = sy + 2; row < ay; ++row)
        for (int col = ax; col < pane.x + pane.w; ++col)
            if (g_back[row * W + col].ch == '-') line = true;
    LS_CHECK_MSG(line, "no squelch line over the history");
}

static int s_fm_freq_apply_calls;
static ls_act_status_t fm_test_freq_apply(const ls_args_t *args, ls_val_t *out)
{
    (void)out;
    s_fm_tuned_hz = args->v[0].i;
    s_fm_tuned_mhz = (float)s_fm_tuned_hz / 1000000.0f;
    FM.freq_hz = (uint32_t)s_fm_tuned_hz;
    ++s_fm_freq_apply_calls;
    return LS_ACT_OK;
}

LS_CASE(fm_vfo_inline_frequency_entry_applies_cancels_and_obeys_lock)
{
    ls_action_register("fm.freq_hz", "i", LS_CAP_TUNE, fm_test_freq_apply,
                       "Frequency");
    const char *const digits = "146.52";
    for (int orientation = 0; orientation < 2; ++orientation) {
        const tui_rect pane = PANES[orientation];
        FM.mode = FM_MODE_LISTEN;
        FM.freq_hz = orientation ? 160000000u : 145000000u;
        lakeshark_fm_frequency_lock(orientation != 0);
        const uint32_t original = FM.freq_hz;
        const uint32_t old_lock = lakeshark_fm_frequency_lock_hz();
        const bool was_locked = lakeshark_fm_frequency_locked();
        s_fm_freq_apply_calls = 0;
        fm_page_drawn(FM_MODE_LISTEN, 0, pane);

        if (orientation == 0) {
            LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 't'));
        } else {
            int x, y;
            LS_CHECK(find_text("KEYBOARD", &x, &y) || find_text("KEYPAD", &x, &y));
            LS_CHECK(ls_scr_fm.touch(x, y));
        }
        LS_CHECK(!ls_numpad_active());
        fresh(); draw_pane(&ls_scr_fm, pane);
        int x, y;
        LS_CHECK(find_text("FREQUENCY / MHz", &x, &y));

        /* Muting stays immediate even while the inline editor owns digits. */
        s_audio_vol = 37; s_audio_muted = false;
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'b'));
        LS_CHECK(s_audio_muted); LS_EQ_INT(s_audio_vol, 37);
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'b'));
        LS_CHECK(!s_audio_muted); LS_EQ_INT(s_audio_vol, 37);

        if (orientation == 0) {
            /* A keypad tap followed by CANCEL is a non-committing edit. */
            LS_CHECK(keypad_char_after_header('1', "FREQUENCY / MHz", pane, &x, &y));
            LS_CHECK(ls_scr_fm.touch(x, y));
            fresh(); draw_pane(&ls_scr_fm, pane);
            LS_CHECK(find_text("CANCEL", &x, &y));
            LS_CHECK(ls_scr_fm.touch(x, y));
            LS_EQ_INT(FM.freq_hz, original);
            LS_EQ_INT(lakeshark_fm_frequency_locked(), was_locked);
            LS_EQ_INT(lakeshark_fm_frequency_lock_hz(), old_lock);
            LS_EQ_INT(s_fm_freq_apply_calls, 0);
            LS_CHECK(!ls_numpad_active());
            LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 't'));
            fresh(); draw_pane(&ls_scr_fm, pane);
        }

        /* An out-of-band value stays in the editor and never calls the tune
           action; lock and carrier survive both the error and cancellation. */
        for (const char *p = "9.9"; *p; ++p)
            LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, *p));
        LS_CHECK(ls_scr_fm.key(LS_TK_ENTER, 0));
        LS_EQ_INT(s_fm_freq_apply_calls, 0);
        LS_EQ_INT(FM.freq_hz, original);
        LS_EQ_INT(lakeshark_fm_frequency_locked(), was_locked);
        LS_EQ_INT(lakeshark_fm_frequency_lock_hz(), old_lock);
        LS_CHECK(!ls_numpad_active());
        fresh(); draw_pane(&ls_scr_fm, pane);
        LS_CHECK(find_text("INVALID RANGE", &x, &y));
        if (orientation == 0) {
            LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
        } else {
            LS_CHECK(find_text("CANCEL", &x, &y));
            LS_CHECK(ls_scr_fm.touch(x, y));
        }
        LS_EQ_INT(FM.freq_hz, original);
        LS_EQ_INT(lakeshark_fm_frequency_locked(), was_locked);
        LS_EQ_INT(lakeshark_fm_frequency_lock_hz(), old_lock);

        /* Reopen cleanly, enter a valid carrier, and apply. One posture
           commits from the visible TUNE button; the other uses Enter. */
        if (orientation == 0) {
            LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 't'));
        } else {
            fresh(); draw_pane(&ls_scr_fm, pane);
            LS_CHECK(find_text("KEYBOARD", &x, &y) || find_text("KEYPAD", &x, &y));
            LS_CHECK(ls_scr_fm.touch(x, y));
        }
        LS_CHECK(!ls_numpad_active());
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '1'));
        for (const char *p = digits + 1; *p; ++p)
            LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, *p));
        LS_EQ_INT(FM.freq_hz, original);
        fresh(); draw_pane(&ls_scr_fm, pane);
        LS_CHECK(find_text("146.52", &x, &y));
        if (orientation == 0) {
            LS_CHECK(find_text("TUNE", &x, &y));
            LS_CHECK(ls_scr_fm.touch(x, y));
        } else {
            LS_CHECK(ls_scr_fm.key(LS_TK_ENTER, 0));
        }
        LS_EQ_INT(s_fm_freq_apply_calls, 1);
        LS_EQ_INT(FM.freq_hz, 146520000u);
        LS_CHECK(lakeshark_fm_frequency_locked());
        LS_EQ_INT(lakeshark_fm_frequency_lock_hz(), 146520000u);
        LS_CHECK(!ls_numpad_active());

        /* Leaving mid-edit must not carry stale digits into the next visit. */
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 't'));
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '1'));
        ls_scr_fm.leave(); ls_scr_fm.enter();
        fresh(); draw_pane(&ls_scr_fm, pane);
        LS_CHECK(!find_text("FREQUENCY / MHz", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 't'));
        fresh(); draw_pane(&ls_scr_fm, pane);
        LS_CHECK(find_text("FREQUENCY / MHz", &x, &y));
        LS_CHECK(!find_text("1_", &x, &y));
        ls_scr_fm.leave();
    }
    s_audio_vol = 60;
}

LS_CASE(fm_pager_counters_come_from_the_decoder_that_is_running)
{
    lssim_rsel_m5 = true;    /* the SX1262 without I/Q, on its FSK route */
    seed_fm();                       /* POCSAG left 12 pages and sync */
    FM.flex_sync = false;
    FM.flex_pages = 7;
    FM.flex_cw_errs = 3;
    char v[8];
    int x, y;

    /* No pager running: no pager rows, and not the last POCSAG session's. */
    fm_page_drawn(FM_MODE_LISTEN, 0, PANES[1]);
    LS_CHECK(!find_text("PAGES", &x, &y));
    LS_CHECK(!find_text("LOCKED", &x, &y));
    LS_CHECK(!find_text("hunting", &x, &y));

    /* FLEX has its own counters. */
    fm_page_drawn(FM_MODE_FLEX, 0, PANES[1]);
    LS_CHECK(pair_value("PAGES", v, 3));
    LS_CHECK_MSG(v[0] == '7' && !is_digit_cell(v[1]), "FLEX VFO pages reads '%s'", v);
    LS_CHECK(pair_value("SYNC", v, 8));
    LS_CHECK_MSG(!strncmp(v, "hunting", 7), "FLEX VFO sync reads '%s'", v);
    fm_page_drawn(FM_MODE_FLEX, 1, PANES[1]);
    LS_CHECK(find_text("7 pg", &x, &y));
    LS_CHECK(find_text("3 err", &x, &y));
    LS_CHECK(find_text("no sync", &x, &y));
    LS_CHECK(!find_text("12 pg", &x, &y));
    LS_CHECK(!find_text("no codewords yet", &x, &y));

    /* POCSAG on an SDR is the one the tape and the counters were written for. */
    fm_page_drawn(FM_MODE_POCSAG, 1, PANES[1]);
    LS_CHECK(find_text("12 pg", &x, &y));
    LS_CHECK(find_text("SYNC", &x, &y));
    /* Before the first page the tape is what there is to see. */
    FM.page_count = 0; ls_pager_clear();
    fm_page_drawn(FM_MODE_POCSAG, 1, PANES[1]);
    LS_CHECK(find_text("no codewords yet", &x, &y));

    /* POCSAG on the chip: its own page and packet counts, never the SDR's. */
    board_usual();
    ls_field_direct(false);
    ls_rsel_set(LS_RSEL_PAGER, LS_RSEL_LORA);
    lssim_field_pager(5, 3);
    FM.freq_hz = 152600000;
    fm_page_drawn(FM_MODE_POCSAG, 1, PANES[1]);
    LS_CHECK(find_text("3 pg", &x, &y));
    LS_CHECK(find_text("5 rx", &x, &y));
    LS_CHECK(!find_text("12 pg", &x, &y));
    fm_page_drawn(FM_MODE_POCSAG, 0, PANES[1]);
    LS_CHECK(pair_value("PAGES", v, 3));
    LS_CHECK_MSG(v[0] == '3' && !is_digit_cell(v[1]), "chip VFO pages reads '%s'", v);
    ls_scr_fm.leave();
    lssim_field_pager(0, 0);
    board_usual();
    lssim_rsel_m5 = false;
}

/* Pages newest first, addresses 100 up, text "msg-<address>", as the decoder
   leaves them. */
static void fm_pages_seed(int n)
{
    memset(FM.pages, 0, sizeof(FM.pages));
    FM.page_head = FM.page_count = 0;
    ls_pager_clear();                       /* the log keeps pages past the ring */
    for (int i = 0; i < n; i++) {
        fm_page_t *p = &FM.pages[FM.page_head];
        p->ts_us = 1000 + i;
        p->address = 100 + (uint32_t)i;
        p->type = 'A';
        snprintf(p->text, sizeof(p->text), "msg-%d", 100 + i);
        FM.page_head = (FM.page_head + 1) % FM_PAGE_LOG_MAX;
        FM.page_count++;
    }
}

static void fm_page_arrives(int address)
{
    fm_page_t *p = &FM.pages[FM.page_head];
    memset(p, 0, sizeof(*p));
    p->ts_us = 1000 + address;
    p->address = (uint32_t)address;
    p->type = 'A';
    snprintf(p->text, sizeof(p->text), "msg-%d", address);
    FM.page_head = (FM.page_head + 1) % FM_PAGE_LOG_MAX;
    if (FM.page_count < FM_PAGE_LOG_MAX) FM.page_count++;
}

LS_CASE(pager_pages_are_whole_and_an_address_shows_its_own)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        seed_fm();
        FM.mode = FM_MODE_POCSAG;
        fm_pages_seed(3);
        ls_scr_fm.enter();
        int x, y;
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-102", &x, &y));
        LS_CHECK(find_text("msg-101", &x, &y));
        LS_CHECK(find_text("msg-100", &x, &y));
        /* A tap on a page leaves its address's pages, a second one all. */
        LS_CHECK(find_text("msg-101", &x, &y) && ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-101", &x, &y));
        LS_CHECK(!find_text("msg-100", &x, &y));
        LS_CHECK(!find_text("msg-102", &x, &y));
        LS_CHECK(find_text("msg-101", &x, &y) && ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-102", &x, &y));
        LS_CHECK(find_text("OLDER", &x, &y) && ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("newer above", &x, &y));
        LS_CHECK(!find_text("msg-102", &x, &y));
        LS_CHECK(find_text("NEWER", &x, &y) && ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(!find_text("newer above", &x, &y));
        LS_CHECK(find_text("msg-102", &x, &y));
        LS_EQ_INT(escaped(PANES[orientation]), 0);
    }
}

LS_CASE(pager_place_stays_on_its_message_as_pages_arrive)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        seed_fm();
        FM.mode = FM_MODE_POCSAG;
        fm_pages_seed(4);
        ls_scr_fm.enter();
        int x, y;

        /* At the newest it stays at the newest. */
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-103", &x, &y));
        fm_page_arrives(104);
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-104", &x, &y));
        LS_CHECK(!find_text("newer above", &x, &y));

        /* Anywhere else the page at the top keeps its place, and what came
           after it is counted, not pushed in. */
        LS_CHECK(ls_scr_fm.key(LS_TK_DOWN, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("1 newer above", &x, &y));
        LS_CHECK(find_text("msg-103", &x, &y));
        LS_CHECK(!find_text("msg-104", &x, &y));
        fm_page_arrives(105);
        fm_page_arrives(106);
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("3 newer above", &x, &y));
        LS_CHECK(find_text("msg-103", &x, &y));
        LS_CHECK(!find_text("msg-106", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_UP, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("2 newer above", &x, &y));
        LS_CHECK(find_text("msg-104", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
    }
}

LS_CASE(esc_gives_all_pages_back_before_anything_else)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        seed_fm();
        FM.mode = FM_MODE_POCSAG;
        fm_pages_seed(3);
        ls_scr_fm.enter();
        int x, y;
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-102", &x, &y) && ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(!find_text("msg-100", &x, &y));

        LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("msg-100", &x, &y));
        LS_CHECK(find_text("DECODED PAGES", &x, &y));

        /* Root ESC is left to the shell, which returns HOME. */
        LS_CHECK(!ls_scr_fm.key(LS_TK_ESC, 0));
    }
}

/* Settings on its first page, then into `menu` by pressing its box. */
static void settings_open(const char *menu, tui_rect pane)
{
    ls_scr_settings.enter();
    fresh();
    draw_pane(&ls_scr_settings, pane);
    if (!menu) return;
    int c, r;
    LS_CHECK_MSG(find_text(menu, &c, &r), "no '%s' box on the first page", menu);
    LS_CHECK(ls_scr_settings.touch(c, r));
    fresh();
    draw_pane(&ls_scr_settings, pane);
}

LS_CASE(every_setting_has_a_box_in_both_postures)
{
    /* Daylight made eleven, and six boxes deep at the three-row
       minimum does not fit a short landscape body; the draw stops at the
       first box that would cross the edge, and the one it would have
       dropped was Daylight's. Every label must be on the glass in both
       postures and in half a landscape pane, which is the tightest case. */
    static const struct { const char *menu; const char *labels[8]; } PAGES_SEEN[] = {
        { NULL,      { "Volume", "Brightness", "Mute", "Screen lock", "Rotate lock", "DISPLAY", "SOUND", "POWER" } },
        { NULL,      { "RADIO", "NETWORK", "SYSTEM" } },
        { "DISPLAY", { "BACK", "Theme", "Daylight", "Font", "Auto dim", "Dim after" } },
        { "SOUND",   { "BACK", "Boot sound", "Voice", "Alert sound", "Vibrate" } },
        { "POWER",   { "BACK", "Power mode", "Watch keeps", "Keyboard light", "Keyboard dim" } },
        { "RADIO",   { "BACK", "LoRa radio", "LoRa module" } },
        { "NETWORK", { "BACK", "Hotspot", "Update", "Update check" } },
        { "SYSTEM",  { "BACK", "Language", "USB autoreboot" } },
    };
    static const int PANE_IDX[] = { 0, 1, 3 };
    s_daylight = false;
    for (unsigned p = 0; p < sizeof(PANE_IDX) / sizeof(PANE_IDX[0]); p++) {
        const tui_rect pane = PANES[PANE_IDX[p]];
        for (unsigned g = 0; g < sizeof(PAGES_SEEN) / sizeof(PAGES_SEEN[0]); g++) {
            settings_open(PAGES_SEEN[g].menu, pane);
            LS_EQ_INT(0, escaped(pane));
            for (unsigned i = 0; i < 8 && PAGES_SEEN[g].labels[i]; i++) {
                int c, r;
                LS_CHECK_MSG(find_text(PAGES_SEEN[g].labels[i], &c, &r),
                             "no '%s' box on a %dx%d pane", PAGES_SEEN[g].labels[i],
                             pane.w, pane.h);
            }
        }
    }
    ls_scr_settings.enter();
}

LS_CASE(every_settings_menu_has_a_back_box_and_esc_goes_back)
{
    static const char *const MENUS[] = { "DISPLAY", "SOUND", "POWER", "RADIO", "NETWORK", "SYSTEM" };
    for (unsigned m = 0; m < sizeof(MENUS) / sizeof(MENUS[0]); m++) {
        settings_open(MENUS[m], PANES[0]);
        int c, r;
        LS_CHECK_MSG(find_text("BACK", &c, &r), "%s has no BACK box", MENUS[m]);
        LS_CHECK(ls_scr_settings.touch(c, r));
        fresh();
        draw_pane(&ls_scr_settings, PANES[0]);
        LS_CHECK_MSG(find_text("Screen lock", &c, &r), "BACK from %s did not go back", MENUS[m]);

        settings_open(MENUS[m], PANES[1]);
        LS_CHECK(ls_scr_settings.key(LS_TK_ESC, 0));
        fresh();
        draw_pane(&ls_scr_settings, PANES[1]);
        LS_CHECK_MSG(find_text("Screen lock", &c, &r), "ESC from %s did not go back", MENUS[m]);
        /* On the first page ESC is the router's, not ours. */
        LS_CHECK(!ls_scr_settings.key(LS_TK_ESC, 0));
    }
}

LS_CASE(the_daylight_box_turns_it_on_and_off_and_keeps_the_theme)
{
    /* One press on, one press off, applied and stored each time,
       and the theme underneath never touched - in both postures. */
    static const int PANE_IDX[] = { 0, 1 };
    for (unsigned p = 0; p < sizeof(PANE_IDX) / sizeof(PANE_IDX[0]); p++) {
        const tui_rect pane = PANES[PANE_IDX[p]];
        s_active = ls_tui_theme_at(2);
        s_daylight = false;
        s_daylight_stored = false;

        settings_open("DISPLAY", pane);
        int c, r;
        LS_CHECK(find_text("Daylight", &c, &r));
        LS_CHECK(ls_scr_settings.touch(c, r));
        LS_CHECK_MSG(s_daylight, "the Daylight box did not turn it on");
        LS_CHECK_MSG(s_daylight_stored, "Daylight went on and was not stored");
        LS_CHECK(ls_tui_get_theme() == ls_tui_theme_at(2));
        LS_CHECK(ls_tui_active_theme() == &ls_theme_daylight);

        fresh();
        draw_pane(&ls_scr_settings, pane);
        LS_CHECK(ls_scr_settings.touch(c, r));
        LS_CHECK_MSG(!s_daylight, "the Daylight box did not turn it off");
        LS_CHECK_MSG(!s_daylight_stored, "Daylight went off and was not stored");
        LS_CHECK_MSG(ls_tui_active_theme() == ls_tui_theme_at(2),
                     "Daylight off did not give back the theme underneath");
    }
    s_active = NULL;
}

/* The column of `ch` on `row`, searching from `from` by `dir`, or -1. */
static int find_on_row(char ch, int row, int from, int dir)
{
    for (int x = from; x >= 0 && x < W; x += dir)
        if (g_back[row * W + x].ch == ch) return x;
    return -1;
}

/* SET's slider called `name` (ls_level.h): - and + at the ends, name and value
   over the travel, which runs from *x0 to *x1 on row *r. */
typedef struct { int r, down, up, x0, x1; char value[8]; } set_level_t;
static bool set_level(const char *name, set_level_t *l)
{
    int c, t;
    if (!find_text(name, &c, &t)) return false;
    l->r = -1;
    for (int y = t; y <= t + 3 && l->r < 0; y++) {
        l->down = find_on_row('-', y, c, -1);
        l->up = l->down < 0 ? -1 : find_on_row('+', y, c, 1);
        if (l->up > 0) l->r = y;
    }
    if (l->r < 0) return false;
    if (l->r == t) l->r++;
    l->x0 = l->down + 4;
    l->x1 = l->up - 4;
    int n = 0;
    for (int x = l->x1 - 5; x <= l->x1; x++) {
        const char ch = (char)g_back[t * W + x].ch;
        if ((ch >= '0' && ch <= '9') || ch == '%') l->value[n++] = ch;
    }
    l->value[n] = 0;
    return n > 0;
}

LS_CASE(the_volume_box_moves_the_volume_the_speaker_uses)
{
    /* The box used to write only the saved setting, so the number on the
       glass changed and the speaker did not until the next boot. Every press
       has to reach the live volume, and the box has to read it back from
       there. Spoken callouts ride the same volume, so this is also what
       makes them louder or quieter. The volume is a level: - and + step it
       by five and it stops at either end rather than wrapping from full to
       silent, and a tap on its bars sets it outright. */
    static const int PANE_IDX[] = { 0, 1 };
    for (unsigned p = 0; p < sizeof(PANE_IDX) / sizeof(PANE_IDX[0]); p++) {
        const tui_rect pane = PANES[PANE_IDX[p]];
        s_audio_vol = 60;
        s_audio_vol_calls = 0;

        settings_open(NULL, pane);
        set_level_t l;
        const bool drawn = set_level("Volume", &l);
        LS_CHECK_MSG(drawn, "the volume slider has no - and + keys");
        if (!drawn) continue;
        LS_CHECK(!strcmp(l.value, "60%"));
        const int r = l.r, up = l.up, down = l.down;
        LS_CHECK(ls_scr_settings.touch(up, r));
        LS_CHECK_MSG(s_audio_vol_calls == 1 && audio_volume_get() == 65,
                     "+ left the live volume at %d after %d call(s)",
                     audio_volume_get(), s_audio_vol_calls);
        LS_EQ_INT(settings_get_volume(), 65);

        fresh();
        draw_pane(&ls_scr_settings, pane);
        LS_CHECK_MSG(set_level("Volume", &l) && !strcmp(l.value, "65%"), "the slider does not show the live volume");
        LS_CHECK(ls_scr_settings.touch(down, r));
        LS_CHECK(ls_scr_settings.touch(down, r));
        LS_EQ_INT(audio_volume_get(), 55);

        /* A bar is a level: the first sets it low, one further right sets
           it higher, straight there and not a step at a time. */
        const int bar0 = l.x0 + 1;
        LS_CHECK(ls_scr_settings.touch(bar0, r));
        const int low = audio_volume_get();
        LS_CHECK_MSG(low > 0 && low <= 15, "the first bar set %d", low);
        fresh();
        draw_pane(&ls_scr_settings, pane);
        LS_CHECK(ls_scr_settings.touch(bar0 + 20, r));
        LS_CHECK_MSG(audio_volume_get() > low + 20, "a bar further right set %d after %d",
                     audio_volume_get(), low);
        fresh();
        draw_pane(&ls_scr_settings, pane);
        s_audio_vol = 55;

        /* Volume edits preserve an explicit mute. */
        s_audio_muted = true;
        LS_CHECK(ls_scr_settings.touch(up, r));
        LS_CHECK_MSG(s_audio_muted, "turning the volume cleared mute");
        s_audio_vol = 55;

        /* It stops at full and at silent. */
        s_audio_vol = 95;
        LS_CHECK(ls_scr_settings.touch(up, r));
        LS_EQ_INT(audio_volume_get(), 100);
        LS_CHECK(ls_scr_settings.touch(up, r));
        LS_EQ_INT(audio_volume_get(), 100);
        s_audio_vol = 5;
        LS_CHECK(ls_scr_settings.touch(down, r));
        LS_CHECK(ls_scr_settings.touch(down, r));
        LS_EQ_INT(audio_volume_get(), 0);

        /* LEFT and RIGHT step it with the box selected. */
        s_audio_vol = 50;
        LS_CHECK(ls_scr_settings.key(LS_TK_RIGHT, 0));
        LS_EQ_INT(audio_volume_get(), 55);
        LS_CHECK(ls_scr_settings.key(LS_TK_LEFT, 0));
        LS_EQ_INT(audio_volume_get(), 50);
    }
    s_audio_vol = 60;
}

/* SET's Volume card is the same slider: the speaker follows the drag in
   fives, the store hears it once, at the lift, and the lift's tap does not
   put it back. Both postures. */
LS_CASE(settings_volume_slider_follows_a_drag_and_saves_once)
{
    static const int PANE_IDX[] = { 0, 1 };
    for (unsigned p = 0; p < sizeof(PANE_IDX) / sizeof(PANE_IDX[0]); p++) {
        const tui_rect pane = PANES[PANE_IDX[p]];
        s_audio_vol = 10;
        s_vol = 10;
        s_audio_vol_calls = s_audio_previews = 0;
        settings_open(NULL, pane);
        int c, t;
        set_level_t l;
        const bool drawn = set_level("Volume", &l);
        LS_CHECK(drawn);
        if (!drawn) continue;
        LS_CHECK(!strcmp(l.value, "10%"));
        const int r = l.r, lo = l.x0, hi = l.x1;
        rec_watch_sim_finger(true, lo, r, lo, r);
        fresh(); draw_pane(&ls_scr_settings, pane);
        int last = audio_volume_get();
        for (int k = 1; k <= 4; ++k) {
            rec_watch_sim_finger(true, lo, r, lo + (hi - lo) * k / 4, r);
            fresh(); draw_pane(&ls_scr_settings, pane);
            LS_CHECK_MSG(audio_volume_get() > last, "move %d left the volume at %d", k, audio_volume_get());
            LS_EQ_INT(audio_volume_get() % 5, 0);
            last = audio_volume_get();
            LS_EQ_INT(s_audio_vol_calls, 0);
            LS_EQ_INT(settings_get_volume(), 10);
        }
        LS_EQ_INT(audio_volume_get(), 100);
        LS_CHECK(set_level("Volume", &l) && !strcmp(l.value, "100%"));
        rec_watch_sim_finger(true, lo, r, lo + (hi - lo) / 2, r);
        fresh(); draw_pane(&ls_scr_settings, pane);
        const int middle = audio_volume_get();
        LS_CHECK(middle > 30 && middle < 70);
        LS_CHECK(ls_scr_settings.touch(lo, r));
        LS_EQ_INT(audio_volume_get(), middle);
        rec_watch_sim_finger(false, 0, 0, 0, 0);
        fresh(); draw_pane(&ls_scr_settings, pane);
        LS_EQ_INT(s_audio_vol_calls, 1);
        LS_EQ_INT(settings_get_volume(), middle);
        /* Still the first page, nothing opened from under the finger. */
        LS_CHECK(find_text("Screen lock", &c, &t));
        fresh(); draw_pane(&ls_scr_settings, pane);
        LS_EQ_INT(s_audio_vol_calls, 1);
        ls_shim_time_advance(300000);
    }
    s_audio_vol = 60;
}

LS_CASE(the_theme_box_under_daylight_steps_the_theme_and_keeps_daylight)
{

    s_active = ls_tui_theme_at(0);
    s_daylight = true;
    s_theme_stored = -1;

    settings_open("DISPLAY", PANES[1]);
    int c, r;
    LS_CHECK(find_text("Theme", &c, &r));
    LS_CHECK(ls_scr_settings.touch(c, r));

    LS_CHECK_MSG(s_daylight, "pressing Theme under Daylight turned Daylight off");
    LS_CHECK(ls_tui_active_theme() == &ls_theme_daylight);
    LS_CHECK_MSG(ls_tui_get_theme() == ls_tui_theme_at(1),
                 "the theme under Daylight did not step");
    LS_EQ_INT(1, s_theme_stored);

    /* Not silent: the box's own value changed to name what comes back. */
    fresh();
    draw_pane(&ls_scr_settings, PANES[1]);
    char want[48];
    snprintf(want, sizeof(want), "%s, after Daylight", ls_tui_theme_at(1)->name);
    int vc, vr;
    LS_CHECK_MSG(find_text(want, &vc, &vr), "the Theme box does not read '%s'", want);

    /* And turning Daylight off afterwards draws the theme that was stepped to. */
    s_daylight = false;
    LS_CHECK(ls_tui_active_theme() == ls_tui_theme_at(1));
    s_active = NULL;
}

/* A screen that overwrites its own frame. */

static int border_breaks(tui_rect pane, int *out_x, int *out_y, char *out_ch)
{
    int breaks = 0;
    for (int side = 0; side < 2; side++) {
        const int x = side ? pane.x + pane.w - 1 : pane.x;
        if (x < 0 || x >= W) continue;

        int top = -1;
        for (int y = pane.y; y < pane.y + pane.h && y < H; y++) {
            const tui_cell cell = g_back[y * W + x];
            const char c = cell.ch;
            if (cell.face&TUI_FACE) {
                /* Independent keys have their own rails. Never pair a
                   bottom corner with a different panel's top corner. */
                if ((cell.face&TUI_TEXT)==TUI_TOP) top=y;
                else if ((cell.face&TUI_TEXT)==TUI_BOTTOM) top=-1;
                else if (!(cell.face&(TUI_LEFT|TUI_RIGHT))) breaks++;
                continue;
            }
            if (c == '+') {
                if (top >= 0) {
                    /* Two corners with only blank between them are the
                       bottom of one box and the top of the next, which is
                       how a stack of tiles looks and is not damage. A run
                       that is neither all side nor all gap has had
                       something written into it. */
                    int side = 0, gap = 0;
                    for (int j = top + 1; j < y; j++) {
                        const char c = g_back[j * W + x].ch;
                        if (c == '|') side++;
                        else if (c == ' ' || c == SENTINEL) gap++;
                    }
                    const int span = y - top - 1;
                    if (span > 0 && side != span && gap != span) {
                        for (int j = top + 1; j < y; j++) {
                            const char c = g_back[j * W + x].ch;
                            if (c == '|') continue;
                            breaks++;
                            if (out_x) { *out_x = x; *out_y = j;
                                         *out_ch = c; out_x = NULL; }
                        }
                    }
                }
                top = y;
            }
        }
    }
    return breaks;
}

LS_CASE(no_screen_eats_its_own_border_at_either_real_width)
{
    seed_health();
    static const int REAL[] = { 0, 1 };   /* landscape body, portrait body */

    for (int s = 0; s < N_SCREENS; s++)
        for (unsigned i = 0; i < sizeof(REAL) / sizeof(REAL[0]); i++) {
            const tui_rect p = PANES[REAL[i]];
            if (SCREENS[s]->enter) SCREENS[s]->enter();
            fresh();
            draw_pane(SCREENS[s], p);
            int bx = -1, by = -1; char bc = 0;
            const int n = border_breaks(p, &bx, &by, &bc);
            LS_CHECK_MSG(n == 0,
                         "%s writes over its frame %d times on a %dx%d pane, "
                         "first at col %d row %d with '%c'",
                         SCREENS[s]->name, n, p.w, p.h, bx, by,
                         bc >= 0x20 && bc < 0x7F ? bc : '?');
        }
}

/* DIAG joins them, because it now hit-tests its own targets. Its
   blocks are in the middle third of the pane, which is exactly where the
   router's fallback means ENTER - and this page now has four things ENTER
   could plausibly do. */
static const ls_tui_screen_t *const CLAIMERS[] = {
    &ls_scr_settings, &ls_scr_home, &ls_scr_diag,
};
#define N_CLAIMERS ((int)(sizeof(CLAIMERS) / sizeof(CLAIMERS[0])))

LS_CASE(a_screen_that_hit_tests_its_own_targets_claims_every_tap_in_its_pane)
{
    seed_health();

    for (int c = 0; c < N_CLAIMERS; c++) {
        const ls_tui_screen_t *scr = CLAIMERS[c];
        LS_CHECK_MSG(scr->touch != NULL, "%s has no touch handler", scr->name);
        if (!scr->touch) continue;

        for (int p = 0; p < N_PANES; p++) {
            const tui_rect pane = PANES[p];
            if (pane.w < 8 || pane.h < 6) continue;   /* nothing is drawn */

            if (scr->enter) scr->enter();
            fresh();
            draw_pane(scr, pane);

            int refused = 0, first_x = -1, first_y = -1;
            for (int y = pane.y; y < pane.y + pane.h; y++)
                for (int x = pane.x; x < pane.x + pane.w; x++) {
                    if (scr->touch(x, y)) continue;
                    if (first_x < 0) { first_x = x; first_y = y; }
                    refused++;
                }

            LS_CHECK_MSG(refused == 0,
                         "%s let %d of %d taps fall through to the router on a "
                         "%dx%d pane, first at (%d,%d)",
                         scr->name, refused, pane.w * pane.h,
                         pane.w, pane.h, first_x, first_y);
        }
    }
}

/* --------------------------------------------- DIAG detail -- */

/* Somewhere on the pane, as text. The detail pages are lists of named rows,
   so what is worth asserting is that a named row IS there - a co-ordinate
   would pin a layout that is free to move. */
static bool diag_has(tui_rect pane, const char *needle)
{
    for (int y = pane.y; y < pane.y + pane.h && y < H; y++) {
        char line[W + 1];
        row_text(y, line, sizeof(line));
        if (strstr(line, needle)) return true;
    }
    return false;
}

static const tui_rect DIAG_PANE = { 1, 4, 52, 66 };

static void diag_fresh(void)
{
    /* ESC twice: once to close whatever a previous case left open, and the
       second is harmless - the screen hands an unclaimed ESC back. */
    ls_scr_diag.key(LS_TK_ESC, 0);
    ls_scr_diag.key(LS_TK_ESC, 0);
    ls_shim_task_execute_on_create(pdTRUE);
    if (ls_scr_diag.enter) ls_scr_diag.enter();
    ls_shim_task_execute_on_create(pdFALSE);
    fresh();
    draw_pane(&ls_scr_diag, DIAG_PANE);
}

extern ls_receiver_diag_t ls_test_receiver_snapshot;
extern bool ls_test_receiver_snapshot_ok;
extern unsigned ls_test_receiver_snapshot_calls;

LS_CASE(diag_trial_actions_and_unknown_before_after_fit_and_preserve_receiver)
{
    static const tui_rect panes[]={ {1,4,52,66},{0,4,118,27},{0,4,78,23},{0,4,39,40} };
    ls_test_receiver_snapshot_ok=true;
    memset(&ls_test_receiver_snapshot,0,sizeof(ls_test_receiver_snapshot));
    for (unsigned i=0;i<sizeof(panes)/sizeof(panes[0]);i++) {
        diag_fresh(); ls_scr_diag.key(LS_TK_CHAR,'e');
        LS_CHECK(ls_scr_diag.key(LS_TK_CHAR,'x'));
        fresh(); draw_pane(&ls_scr_diag,panes[i]);
        LS_CHECK(diag_has(panes[i],"NO BASELINE"));
        LS_CHECK(diag_has(panes[i],"? / ?"));
        LS_CHECK(!diag_has(panes[i],"0 / 0"));
        LS_CHECK(diag_has(panes[i],"unavailable until"));
        LS_CHECK(ls_scr_diag.key(LS_TK_CHAR,'b'));
        fresh(); draw_pane(&ls_scr_diag,panes[i]);
        LS_CHECK(diag_has(panes[i],"BASELINE SAVED"));
        LS_CHECK(diag_has(panes[i],"? / ?"));
        LS_EQ_INT(0,border_breaks(panes[i],NULL,NULL,NULL));
        LS_EQ_INT(0,escaped(panes[i]));
        LS_CHECK(ls_scr_diag.key(LS_TK_CHAR,'c'));
        fresh(); draw_pane(&ls_scr_diag,panes[i]);
        LS_CHECK(diag_has(panes[i],"TIME UNKNOWN"));
        LS_EQ_INT(ls_test_receiver_snapshot.rx_state,LS_RECEIVER_RX_UNKNOWN);
    }
    ls_scr_diag.key(LS_TK_CHAR,'x');
    ls_scr_diag.key(LS_TK_ESC,0);
    ls_test_receiver_snapshot_ok=false;
}

LS_CASE(diag_reception_check_is_read_only_cached_and_clears_failed_refresh)
{
    memset(&ls_test_receiver_snapshot, 0, sizeof(ls_test_receiver_snapshot));
    ls_test_receiver_snapshot_ok = true;
    ls_test_receiver_snapshot.app_known = true;
    strcpy(ls_test_receiver_snapshot.app, "FM");
    strcpy(ls_test_receiver_snapshot.demod, "NFM");
    ls_test_receiver_snapshot.rx_state = LS_RECEIVER_RX_ACTIVE;
    ls_test_receiver_snapshot.iq_rate_known = true;
    ls_test_receiver_snapshot.iq_bytes_per_second = 491520;
    ls_test_receiver_snapshot.valid_count_known = true;
    ls_test_receiver_snapshot.requested_frequency_known = true;
    ls_test_receiver_snapshot.requested_frequency_hz = 851012500;
    ls_shim_time_set(1000000);
    diag_fresh();
    const unsigned calls = ls_test_receiver_snapshot_calls;
    ls_scr_diag.key(LS_TK_CHAR, 'e');
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_EQ_INT(calls + 1, ls_test_receiver_snapshot_calls);
    LS_CHECK(diag_has(DIAG_PANE, "RECEPTION CHECK"));
    LS_CHECK(diag_has(DIAG_PANE, "FM / NFM"));
    LS_CHECK(diag_has(DIAG_PANE, "SAMPLES FLOWING"));
    LS_CHECK(diag_has(DIAG_PANE, "491520 B/s"));
    LS_CHECK(diag_has(DIAG_PANE, "851.012500 MHz"));
    LS_CHECK(diag_has(DIAG_PANE, "frequency, mode and antenna"));
    LS_CHECK(diag_has(DIAG_PANE, "not RF validation"));
    ls_shim_time_advance(500000);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_EQ_INT(calls + 1, ls_test_receiver_snapshot_calls);
    ls_test_receiver_snapshot_ok = false;
    ls_shim_time_advance(600000);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_EQ_INT(calls + 2, ls_test_receiver_snapshot_calls);
    LS_CHECK(diag_has(DIAG_PANE, "STATE UNAVAILABLE"));
    LS_CHECK(!diag_has(DIAG_PANE, "491520 B/s"));
    LS_CHECK(!diag_has(DIAG_PANE, "851.012500 MHz"));
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_reception_reason_and_action_fit_portrait_and_landscape)
{
    static const tui_rect panes[] = {
        {1, 4, 52, 66}, {0, 4, 118, 27}, {0, 4, 78, 23}, {0, 4, 39, 40}
    };
    memset(&ls_test_receiver_snapshot, 0, sizeof(ls_test_receiver_snapshot));
    ls_test_receiver_snapshot_ok = true;
    ls_test_receiver_snapshot.parked_known = true;
    ls_test_receiver_snapshot.parked = true;
    ls_shim_time_set(3000000);
    for (unsigned i = 0; i < sizeof(panes) / sizeof(panes[0]); ++i) {
        diag_fresh();
        ls_scr_diag.key(LS_TK_CHAR, 'e');
        fresh(); draw_pane(&ls_scr_diag, panes[i]);
        LS_CHECK(diag_has(panes[i], "RECEIVER PARKED"));
        LS_CHECK(diag_has(panes[i], "NEXT:"));
        LS_CHECK(diag_has(panes[i], "Open FM"));
        LS_CHECK(diag_has(panes[i], "unavailable"));
        LS_EQ_INT(0, border_breaks(panes[i], NULL, NULL, NULL));
    }
    ls_test_receiver_snapshot_ok = false;
    ls_scr_diag.key(LS_TK_ESC, 0);
}

#include "ls_ota_core.h"
extern bool ls_test_sd_mounted;
extern esp_err_t ls_test_sd_result;
extern unsigned ls_test_sd_mount_calls, ls_test_sd_check_calls;

LS_CASE(diag_sd_worker_rechecks_mounted_media_and_caches_failure)
{
    diag_fresh();
    ls_shim_task_execute_on_create(pdTRUE);
    ls_test_sd_result = ESP_OK;
    ls_test_sd_mounted = true;
    const unsigned mounts = ls_test_sd_mount_calls;
    const unsigned checks = ls_test_sd_check_calls;
    ls_scr_diag.key(LS_TK_CHAR, 's');
    LS_CHECK(strcmp(ls_shim_task_last_name(), "diag_sd") == 0);
    LS_EQ_INT(3072, ls_shim_task_last_stack_depth());
    LS_EQ_INT(mounts, ls_test_sd_mount_calls);
    LS_EQ_INT(checks + 1, ls_test_sd_check_calls);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, " free"));
    LS_CHECK(diag_has(DIAG_PANE, "0s ago"));
    ls_test_sd_result = ESP_FAIL;
    ls_scr_diag.key(LS_TK_CHAR, 's');
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "not readable"));
    ls_shim_time_advance(200000000);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "3m ago"));          /* the answer ages, it is not asked again */
    LS_EQ_INT(mounts, ls_test_sd_mount_calls);
    const unsigned after = ls_test_sd_check_calls;
    for (int i = 0; i < 5; i++) { fresh(); draw_pane(&ls_scr_diag, DIAG_PANE); }
    LS_EQ_INT(after, ls_test_sd_check_calls);
    LS_CHECK(ls_test_sd_mounted);
    ls_test_sd_mounted = false;
    ls_test_sd_result = ESP_ERR_NOT_SUPPORTED;
    ls_shim_task_execute_on_create(pdFALSE);
}

LS_CASE(diag_sensor_contention_keeps_the_same_sample_and_heading)
{
    imu_fitted(true);
    ls_shim_time_set(1000000);
    diag_fresh(); ls_scr_diag.key(LS_TK_CHAR, 'r');
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "240 deg"));
    s_imu_read_ok = false;
    ls_shim_time_advance(2000000);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "240 deg"));
    LS_CHECK(diag_has(DIAG_PANE, "2 s ago"));
    LS_CHECK(!diag_has(DIAG_PANE, "read failed"));
    s_imu_read_ok = true;
    imu_fitted(false);
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_p25_distinguishes_stopped_stalled_and_live)
{
    seed_health();
    ls_shim_time_set(2000000);
    p25_health_set_running(true);
    diag_fresh();
    LS_CHECK(diag_has(DIAG_PANE, "running, 1 s ago"));
    ls_shim_time_advance(5000000);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "stalled, 6 s ago"));
    p25_health_set_running(false);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "stopped, 6 s ago"));
    LS_CHECK(diag_has(DIAG_PANE, "1540 ok  9 bad"));
    p25_health_init();
    p25_health_set_running(true);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "running, nothing in yet"));
    p25_health_set_running(false);
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    /* Never ran: no P25 panel, and no state from before. */
    LS_CHECK(!diag_has(DIAG_PANE, "P25"));
    LS_CHECK(!diag_has(DIAG_PANE, "nothing in yet"));
}

LS_CASE(diag_landscape_sensors_remain_touch_accessible)
{
    const tui_rect pane = {0, 4, 118, 27};
    diag_fresh();
    fresh(); draw_pane(&ls_scr_diag, pane);
    int c, r;
    LS_CHECK(find_text("MOTION", &c, &r));
    LS_CHECK(ls_scr_diag.touch(c, r));
    fresh(); draw_pane(&ls_scr_diag, pane);
    LS_CHECK(diag_has(pane, "IMU ICM20948"));
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_lora_owner_and_mesh_budget_have_separate_validity)
{
    s_lora_fitted = true;
    s_lora_fg = true;
    diag_fresh();
    LS_CHECK(diag_has(DIAG_PANE, "in use"));    /* who has it is on the page behind the part */
    ls_scr_diag.key(LS_TK_CHAR, 'r');
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "foreground session"));
    LS_CHECK(diag_has(DIAG_PANE, "stopped"));
    LS_CHECK(diag_has(DIAG_PANE, "unavailable"));
    s_lora_fg = false; s_lora_bg = true;
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "background session"));
    s_lora_bg = false; s_mesh_stats.running = true;
    s_mesh_stats.tx_budget_ms = 250;
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "250 ms left"));
    s_lora_fitted = false;
    memset(&s_mesh_stats, 0, sizeof(s_mesh_stats));
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_clear_requires_confirmation_and_reloads_records)
{
    diag_fresh();
    const int before = ls_errlog_count();
    ls_scr_diag.key(LS_TK_CHAR, 'l');
    ls_scr_diag.key(LS_TK_CHAR, 'c');
    LS_EQ_INT(before, ls_errlog_count());
    ls_scr_diag.key(LS_TK_ESC, 0);
    LS_EQ_INT(before, ls_errlog_count());
    ls_scr_diag.key(LS_TK_CHAR, 'c');
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    int c, r;
    LS_CHECK(find_text("CONFIRM", &c, &r));
    LS_CHECK(ls_scr_diag.touch(c, r));
    LS_EQ_INT(0, ls_errlog_count());
    fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK(diag_has(DIAG_PANE, "none since the last clear"));
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_detail_values_preserve_the_portrait_border)
{
    seed_health(); imu_fitted(true);
    const char *keys = "emarl";
    for (const char *k = keys; *k; k++) {
        diag_fresh(); ls_scr_diag.key(LS_TK_CHAR, *k);
        fresh(); draw_pane(&ls_scr_diag, DIAG_PANE);
        LS_EQ_INT(0, border_breaks(DIAG_PANE, NULL, NULL, NULL));
    }
    imu_fitted(false);
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_opens_the_detail_behind_a_block_and_esc_closes_it)
{

    seed_health();
    imu_fitted(true);
    diag_fresh();

    /* The drawing is up: the motion sensor's box is on it, and fitted. */
    LS_CHECK_MSG(diag_has(DIAG_PANE, "MOTION"),
                 "the motion sensor is not on the screen to open");
    LS_CHECK_MSG(!diag_has(DIAG_PANE, "gyro dps"),
                 "the detail is showing before anything was opened");

    /* R is the sensor block, per the hint row. */
    LS_CHECK(ls_scr_diag.key(LS_TK_CHAR, 'r'));
    fresh();
    draw_pane(&ls_scr_diag, DIAG_PANE);

    LS_CHECK_MSG(diag_has(DIAG_PANE, "accel g"),
                 "the sensor detail does not show the accelerometer axes");
    LS_CHECK_MSG(diag_has(DIAG_PANE, "gyro dps"),
                 "the sensor detail does not show the gyroscope axes");
    LS_CHECK_MSG(diag_has(DIAG_PANE, "BACK"),
                 "the detail has no way out that a finger can reach");

    /* And out again. */
    LS_CHECK(ls_scr_diag.key(LS_TK_ESC, 0));
    fresh();
    draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK_MSG(diag_has(DIAG_PANE, "FREE MEMORY"),
                 "ESC did not bring the front page back");
    LS_CHECK_MSG(!diag_has(DIAG_PANE, "gyro dps"),
                 "the detail is still drawn under the list");

    /* And the other branch, which is the one every board without an
       IMU renders: a sentence, not an empty block. */
    imu_fitted(false);
    diag_fresh();
    LS_CHECK(ls_scr_diag.key(LS_TK_CHAR, 'r'));
    fresh();
    draw_pane(&ls_scr_diag, DIAG_PANE);
    LS_CHECK_MSG(diag_has(DIAG_PANE, "not fitted"),
                 "a board with no IMU gets an empty sensor page rather than "
                 "one that says so");
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(diag_hands_esc_back_when_no_detail_is_open)
{

    seed_health();
    diag_fresh();
    LS_CHECK_MSG(!ls_scr_diag.key(LS_TK_ESC, 0),
                 "DIAG ate an ESC with no detail open - the shell's own back "
                 "is gone from this screen");

    LS_CHECK(ls_scr_diag.key(LS_TK_CHAR, 'm'));
    LS_CHECK_MSG(ls_scr_diag.key(LS_TK_ESC, 0),
                 "ESC did not close an open detail");
    LS_CHECK_MSG(!ls_scr_diag.key(LS_TK_ESC, 0),
                 "the second ESC was eaten too");
}

LS_CASE(every_diag_block_opens_something_different)
{
    /* Four blocks, four pages. A key that opened the wrong one, or the same
       one twice, is a layout error nothing else here would catch. */
    static const struct { char key; const char *proof; } BLOCK[] = {
        { 'e', "DECLARED ENDPOINTS" },
        { 'm', "FREE / LARGEST BLOCK" },
        { 'a', "AW86224" },
        { 'r', "IMU ICM20948" },
    };

    seed_health();
    for (int i = 0; i < 4; i++) {
        diag_fresh();
        LS_CHECK(ls_scr_diag.key(LS_TK_CHAR, BLOCK[i].key));
        fresh();
        draw_pane(&ls_scr_diag, DIAG_PANE);
        LS_CHECK_MSG(diag_has(DIAG_PANE, BLOCK[i].proof),
                     "'%c' did not open the page carrying \"%s\"",
                     BLOCK[i].key, BLOCK[i].proof);
        for (int j = 0; j < 4; j++) {
            if (j == i) continue;
            LS_CHECK_MSG(!diag_has(DIAG_PANE, BLOCK[j].proof),
                         "'%c' opened a page carrying \"%s\" as well",
                         BLOCK[i].key, BLOCK[j].proof);
        }
    }
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(a_diag_detail_keeps_the_other_half_of_the_diagnosis)
{
    /* The drawing of the board stays while a page is open, and so do the
       figures of the P25 decoder: at the foot in portrait, under the drawing
       in landscape. The page whose job is "what exactly is not working" should
       not make you close one answer to read another. */
    static const tui_rect LAND = { 0, 4, 118, 27 };
    seed_health();
    p25_health_set_running(true);
    diag_fresh();
    LS_CHECK(diag_has(DIAG_PANE, "RECEIVER AND P25"));
    LS_CHECK(diag_has(DIAG_PANE, "1540 ok  9 bad"));

    LS_CHECK(ls_scr_diag.key(LS_TK_CHAR, 'e'));
    for (int i = 0; i < 2; i++) {
        const tui_rect pane = i ? LAND : DIAG_PANE;
        fresh();
        draw_pane(&ls_scr_diag, pane);
        LS_CHECK(diag_has(pane, "HEALTH RECORD"));
        LS_CHECK(diag_has(pane, "BOARD"));
        LS_CHECK_MSG(diag_has(pane, "1540 ok  9 bad"), "opening a detail took the P25 figures off the screen");
        LS_EQ_INT(0, escaped(pane));
    }
    p25_health_set_running(false);
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(a_diag_detail_stays_inside_every_pane_it_is_offered)
{
    /* Including the panes too small to draw a page in at all, which is where
       a body rect computed as h-4 goes negative. */
    seed_health();
    for (int b = 0; b < 4; b++) {
        static const char KEYS[] = { 'e', 'm', 'a', 'r' };
        for (int p = 0; p < N_PANES; p++) {
            ls_scr_diag.key(LS_TK_ESC, 0);
            if (ls_scr_diag.enter) ls_scr_diag.enter();
            ls_scr_diag.key(LS_TK_CHAR, KEYS[b]);
            fresh();
            draw_pane(&ls_scr_diag, PANES[p]);
            LS_CHECK_MSG(escaped(PANES[p]) == 0,
                         "detail '%c' escaped a %dx%d pane", KEYS[b],
                         PANES[p].w, PANES[p].h);
        }
    }
    ls_scr_diag.key(LS_TK_ESC, 0);
}

LS_CASE(journal_distinguishes_saved_entry_sensors_from_live_sensors)
{
    ls_scr_journal.enter();
    ls_scr_journal.key(LS_TK_ENTER,0);
    ls_scr_journal.key(LS_TK_CHAR,'v');
    fresh();draw_pane(&ls_scr_journal,PANES[1]);
    LS_CHECK(diag_has(PANES[1],"ENTRY ATTACHMENTS"));
    LS_EQ_INT(escaped(PANES[1]),0);
    ls_scr_journal.key(LS_TK_BACKSPACE,0);
    ls_scr_journal.key(LS_TK_CHAR,'v');
    fresh();draw_pane(&ls_scr_journal,PANES[1]);
    LS_CHECK(diag_has(PANES[1],"LIVE ATTACHMENTS"));
    ls_scr_journal.leave();
}

void ls_map_center(double lat, double lon) { (void)lat; (void)lon; }
int ls_map_preview_app(tui_surface *sf, tui_rect area, double lat, double lon, int zoom, unsigned names, const char **why)
{ (void)sf; (void)area; (void)lat; (void)lon; (void)zoom; (void)names; *why = NULL; return 2; }
void ls_map_stats(ls_map_stats_t *out) { memset(out, 0, sizeof(*out)); }

LS_CASE(compact_controls_keep_values_and_keyboard_focus)
{
    fresh();
    tui_rect a=tui_rect_make(2,2,110,24);
    /* A keyboard user gets the compact bar; thumbs alone get a taller one. */
    ls_shim_keypad(1);
    LS_EQ_INT(ls_btn_raised_height(a,5),3);
    ls_shim_keypad(0);
    LS_EQ_INT(ls_btn_raised_height(a,5),4);
    ls_shim_keypad(-1);
    ls_btn_t btn[]={{"FIRST","ON",'a',true,false},{"BLOCKED",NULL,'b',false,true},{"LAST","OFF",'c',false,false}};
    ls_btn_bar_raised(&g_sf,tui_rect_make(a.x,a.y,a.w,3),btn,3,-1);
    int slot=0,focus=-1;
    LS_CHECK(ls_btn_navigate(LS_TK_RIGHT,&slot,&focus,false));
    LS_EQ_INT(focus,0);
    ls_btn_navigate(LS_TK_RIGHT,&slot,&focus,false);
    LS_EQ_INT(focus,2);
    ls_btn_navigate(LS_TK_LEFT,&slot,&focus,false);
    LS_EQ_INT(focus,0);
    LS_CHECK(!ls_btn_enabled(0,1));
    LS_CHECK(diag_has(a,"FIRST ON"));
    LS_CHECK(diag_has(a,"LAST OFF"));

    /* TAB goes round; with no key on the page it stays, and comes back. */
    for (int i = 0; i < 9; i++) LS_CHECK(ls_btn_navigate(LS_TK_TAB,&slot,&focus,false));
    LS_CHECK(focus >= 0);
    ls_btn_forget();
    LS_CHECK(ls_btn_navigate(LS_TK_TAB,&slot,&focus,false));
    LS_CHECK(ls_btn_navigate(LS_TK_TAB,&slot,&focus,true));
}

LS_CASE(fm_waterfall_shortcuts_do_not_tune_or_change_receiver_gain)
{
    const ls_tui_screen_t *screens[] = {&ls_scr_fm};
    for (int i=0;i<1;i++) {
        if(screens[i]->enter)screens[i]->enter();
        screens[i]->key(LS_TK_CHAR,'3');
        ls_wf_cfg_t before=*ls_wf_cfg();
        screens[i]->key(LS_TK_CHAR,'f');
        LS_CHECK(ls_wf_cfg()->grain != before.grain);
        screens[i]->key(LS_TK_CHAR,'g');
        LS_CHECK(ls_wf_cfg()->range != before.range);
        screens[i]->key(LS_TK_CHAR,'h');
        LS_CHECK(ls_wf_cfg()->paused != before.paused);
        ls_wf_cfg_set(&before);
        if(screens[i]->leave)screens[i]->leave();
    }
}

LS_CASE(button_shortcuts_and_disabled_touch_follow_displayed_controls)
{
    fresh();
    ls_btn_t buttons[]={{"READ","CARD",'r',false,false},{"SEND","BUSY",'t',false,true}};
    tui_rect bar={2,3,44,7};
    ls_btn_bar_raised(&g_sf,bar,buttons,2,-1);
    LS_EQ_INT(ls_btn_shortcut('R',0),0);
    LS_EQ_INT(ls_btn_shortcut('t',0),-1);
    for(int y=bar.y;y<bar.y+bar.h;y++)for(int x=bar.x;x<bar.x+bar.w;x++)
        LS_CHECK(ls_btn_hit(x,y)!=1);
    ls_btn_clear_hits();
    LS_EQ_INT(ls_btn_shortcut('r',0),-1);
    for(int y=bar.y;y<bar.y+bar.h;y++)for(int x=bar.x;x<bar.x+bar.w;x++)
        LS_EQ_INT(ls_btn_hit(x,y),-1);
}

static ls_iq_control_status_t s_fm_receiver = {
    .receiver_streaming = true, .tune_state = LS_IQ_RESULT_EFFECTIVE,
};
void fm_get_receiver_status(ls_iq_control_status_t *out) { *out = s_fm_receiver; }

#include "ls_radio_panel.h"
#include "scan_engine.h"
#include "scan_channels.h"
#include "ls_numpad.h"

LS_CASE(large_text_radio_controls_survive_both_orientations_and_submenus)
{
    const tui_rect panes[] = {{0,5,34,41}, {0,2,79,17}};
    scan_engine_stop();
    for (unsigned size = 0; size < 2; size++) for (int fm = 0; fm < 2; fm++) {
        ls_radio_view_t view = {.fm=fm, .frequency=851012500, .mode=fm?"NFM":"P25"};
        for (int page = 0; page < 3; page++) {
            ls_radio_panel_t panel = {.focus=-1, .lists=page==1, .scan_choice=page==2};
            fresh(); grid_for(panes[size]);
            ls_radio_panel_draw(&panel, &view, &g_sf, panes[size]);
            LS_EQ_INT(escaped(panes[size]), 0);
            int x,y;
            LS_CHECK(!find_text("larger radio", &x, &y));
            LS_CHECK(panel.nbuttons >= 3 && panel.nbuttons <= 6);
            for (int i = 0; i < panel.nbuttons; i++) {
                bool found = false;
                const char *label = panel.buttons[i].label;
                const int length = (int)strlen(label);
                for (y=panes[size].y; y<panes[size].y+panes[size].h; y++)
                    for (x=panes[size].x; x+length<=panes[size].x+panes[size].w; x++) {
                        if (!panel.buttons[i].dim && ls_btn_hit(x,y) != i) continue;
                        int n=0;
                        while(n<length && g_back[y*W+x+n].ch==label[n]) n++;
                        if(n==length) found=true;
                    }
                LS_CHECK_MSG(found, "missing readable/touchable %s at %dx%d",
                             label, panes[size].w, panes[size].h);
            }
        }
    }
}

/* Key legends follow the attached keyboard, never the orientation; the
   shortcut works either way. */
LS_CASE(key_legends_follow_the_keyboard_not_the_orientation)
{
    ls_btn_t button = {"SCAN", "OFF", 's', false, false};
    const tui_rect portrait = {0,5,34,41}, landscape = {0,2,79,17};
    int x,y;
    for (int keyboard = 0; keyboard < 2; keyboard++) {
        ls_shim_keypad(keyboard);
        fresh(); grid_for(portrait);
        ls_btn_bar_raised(&g_sf, tui_rect_make(3,36,28,5), &button, 1, -1);
        LS_CHECK(find_text("SCAN", &x, &y));
        LS_EQ_INT(ls_btn_hit(x,y), 0);
        LS_EQ_INT(ls_btn_shortcut('s',0), 0);
        LS_EQ_INT(find_text("[s]", &x, &y), keyboard);
        fresh(); grid_for(landscape);
        ls_btn_bar_raised(&g_sf, tui_rect_make(3,10,28,5), &button, 1, -1);
        LS_EQ_INT(ls_btn_shortcut('s',0), 0);
        LS_EQ_INT(find_text("[s]", &x, &y), keyboard);
    }
    ls_shim_keypad(-1);
}

LS_CASE(large_portrait_exposes_all_settings_and_maps_last_touch_correctly)
{
    const tui_rect pane = {0,5,34,41};
    settings_open(NULL, pane);
    /* The two locks by their first word: nothing is cut in the middle. */
    const char *labels[] = {"Volume", "Brightness", "Mute", "Screen", "Rotate",
        "DISPLAY", "SOUND", "POWER", "SYSTEM"};
    int x,y;
    for (unsigned i=0; i<sizeof(labels)/sizeof(labels[0]); i++)
        LS_CHECK_MSG(find_text(labels[i], &x, &y), "missing setting %s", labels[i]);
    settings_open("SYSTEM", pane);
    bool before = settings_get_usb_autoreboot();
    LS_CHECK(find_text("USB autoreboot", &x, &y));
    LS_CHECK(ls_scr_settings.touch(x,y));
    LS_CHECK(settings_get_usb_autoreboot() != before);
    settings_set_usb_autoreboot(before);
    LS_EQ_INT(escaped(pane),0);
}

LS_CASE(rotate_lock_on_the_first_page_holds_the_screen_where_it_is)
{
    const tui_rect pane = {0,5,34,41};
    settings_set_auto_rotate(true);
    settings_open(NULL, pane);
    int x, y;
    LS_CHECK(find_text("Rotate", &x, &y));
    LS_CHECK(ls_scr_settings.touch(x, y));
    LS_CHECK_MSG(!settings_get_auto_rotate(), "rotate lock on left auto-rotate running");
    settings_open(NULL, pane);
    LS_CHECK(find_text("Rotate", &x, &y));
    LS_CHECK(ls_scr_settings.touch(x, y));
    LS_CHECK(settings_get_auto_rotate());
    LS_EQ_INT(escaped(pane), 0);
}

LS_CASE(radio_dashboard_saved_list_and_touch_scan_use_the_same_controls)
{
    scan_channels_clear();
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    ls_radio_panel_t panel={.focus=-1};
    ls_radio_view_t view={.fm=true,.frequency=154785000,.mode="NFM",.tone_required=13};
    tui_rect pane={1,2,46,63};
    fresh();grid_for(pane);
    ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'l');
    LS_CHECK(panel.lists);
    ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'f');
    ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'f');
    LS_EQ_INT(scan_channels_count(),1);
    LS_EQ_INT(scan_channel_get(0)->freq_hz,154785000);
    LS_EQ_INT(scan_channel_tone(scan_channel_get(0)),13);
    ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'m');
    fresh();ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    /* 2026-10-19: one tap starts. The big key names what it will scan. */
    int x,y;LS_CHECK(find_text("SCAN 1 CHANNEL",&x,&y));
    LS_CHECK(!scan_engine_active());
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_CHECK(!panel.scan_choice);
    LS_CHECK(scan_engine_active());
    ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'h');
    LS_CHECK(scan_engine_manual_hold());
    ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'x');
    LS_CHECK(!scan_engine_active());
    scan_channels_clear();
}

LS_CASE(fm_spectrum_tab_preserves_the_running_held_channel_scan)
{
    const tui_rect pane = PANES[1];
    scan_engine_stop();
    scan_channels_clear();
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    LS_CHECK(scan_channel_add("held", 154785000, SCAN_MODE_NFM, 0) >= 0);
    fm_page_drawn(FM_MODE_LISTEN, 0, pane);
    scan_engine_start();
    scan_engine_hold(true);
    LS_CHECK(scan_engine_active());
    LS_CHECK(scan_engine_manual_hold());

    int x, y;
    LS_CHECK(find_text("SPECTRUM", &x, &y));
    LS_CHECK(ls_scr_fm.touch(x, y));
    LS_CHECK_MSG(scan_engine_active(), "opening FM Spectrum stopped the scan engine");
    LS_CHECK_MSG(scan_engine_manual_hold(), "opening FM Spectrum cleared manual hold");

    /* A deliberate manual retune still takes control from the scanner. */
    ls_action_register("fm.freq_hz", "i", LS_CAP_TUNE, fm_test_freq, "test frequency");
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, '['));
    LS_CHECK(!scan_engine_active());

    /* Starting an actual waterfall sweep takes tuner ownership from the
       channel scanner; only opening the Spectrum view is view-only. */
    FM.mode = FM_MODE_LISTEN;
    ls_scr_fm_show_page(0);
    scan_engine_start();
    scan_engine_hold(true);
    LS_CHECK(scan_engine_active());
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'w'));
    LS_CHECK_MSG(!scan_engine_active(), "starting FM sweep left channel scanning active");
    scan_channels_clear();
    ls_scr_fm.leave();
}

LS_CASE(gps_and_mixed_scan_buttons_match_touch_and_keyboard)
{
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    scan_engine_set_mixed(false); scan_engine_set_location(false);
    ls_radio_panel_t panel={.focus=-1};
    ls_radio_view_t view={.mode="P25"};
    tui_rect pane={1,2,46,63}; fresh(); grid_for(pane);
    ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    /* GPS: the rail's third key on a list scan, one tap each way. */
    int x,y; LS_CHECK(find_text("GPS OFF",&x,&y));
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_CHECK(scan_engine_location());
    fresh();ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    LS_CHECK(find_text("GPS ON",&x,&y));
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_CHECK(!scan_engine_location());
    /* Mixed audio and the GPS filter are both rows of SETUP, FM and P25. */
    for (int fm = 0; fm < 2; fm++) {
        const ls_opt_ctx_t *ctx = ls_scan_options(fm, -1);
        bool mixed = false, gps = false;
        for (int i = 0; i < ctx->n; i++) {
            if (!strcmp(ctx->opt[i].label, "Mixed P25 + FM")) mixed = true;
            if (!strcmp(ctx->opt[i].label, "GPS coverage filter")) gps = true;
        }
        LS_CHECK(mixed); LS_CHECK(gps);
    }
    scan_engine_set_mixed(false);
}

LS_CASE(saved_channel_list_blank_space_does_not_select_an_unseen_row)
{
    scan_engine_stop();
    scan_channels_clear();
    for (int i = 0; i < 20; i++)
        scan_channel_add("Test", 150000000 + i * 12500, SCAN_MODE_NFM, 0);
    ls_radio_panel_t panel = {.focus = -1, .lists = true};
    ls_radio_view_t view = {.fm = true, .mode = "NFM"};
    tui_rect pane = {1, 2, 46, 63};
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    int rows = (panel.list_area.h - 7) / 3;
    ls_radio_panel_touch(&panel, &view, panel.list_area.x + 3,
                         panel.list_area.y + 2 + rows * 3);
    LS_EQ_INT(panel.selected, 0);
    ls_radio_panel_touch(&panel, &view, panel.list_area.x + 3, panel.list_area.y + 5);
    LS_EQ_INT(panel.selected, 1);
    scan_channels_clear();
}

/* ---------------------------------------------------- the scanner's deck -- */

/* The two controls the screen owns, as a screen hands them over. */
static int s_deck_vol = -1, s_deck_sql = -1;
static void deck_set_vol(int pct) { s_deck_vol = pct; }
static void deck_set_sql(int pct) { s_deck_sql = pct; }

static ls_radio_view_t deck_view(bool hooks)
{
    ls_radio_view_t v = {.fm = true, .frequency = 154785000, .mode = "NFM",
                         .volume = 50, .gate = 0.30f, .signal = 0.5f,
                         .has_squelch = true};
    v.receiver.receiver_streaming = true;
    if (hooks) { v.set_volume_pct = deck_set_vol; v.set_squelch_pct = deck_set_sql; }
    return v;
}

/* Press the middle of a control the panel says it drew. */
static bool deck_press(ls_radio_panel_t *p, const ls_radio_view_t *v, int card, int part,
                       char *key)
{
    int x, y, w, h;
    if (!ls_radio_panel_control_rect(card, part, &x, &y, &w, &h)) return false;
    const char out = ls_radio_panel_touch(p, v, x + w / 2, y + h / 2);
    if (key) *key = out;
    return true;
}

/* Volume and squelch are on the scanner itself, as targets a thumb can hit,
   in every posture the panel has - that is the whole point of the deck. */
LS_CASE(the_scanner_deck_sets_volume_and_squelch_in_every_posture)
{
    const tui_rect panes[] = {{1, 2, 46, 63}, {0, 5, 34, 41}, {0, 2, 79, 17}};
    for (unsigned i = 0; i < sizeof(panes) / sizeof(panes[0]); i++) {
        scan_engine_stop();
        scan_channels_clear();
        ls_radio_panel_t panel = {.focus = -1};
        ls_radio_view_t view = deck_view(true);
        fresh();
        grid_for(panes[i]);
        ls_radio_panel_draw(&panel, &view, &g_sf, panes[i]);
        LS_CHECK_MSG(escaped(panes[i]) == 0, "the deck drew outside %dx%d",
                     panes[i].w, panes[i].h);

        int x, y, w, h;
        LS_CHECK_MSG(ls_radio_panel_control_rect(0, LS_RADIO_PART_UP, &x, &y, &w, &h),
                     "no volume key at %dx%d", panes[i].w, panes[i].h);
        /* One level or two: where two would be under one finger SETUP has the
           squelch, and the volume stays. */
        const bool two = ls_radio_panel_control_rect(1, LS_RADIO_PART_UP, NULL, NULL, NULL, NULL);
        LS_CHECK_MSG(two || i, "no squelch on the tall pane");
        LS_CHECK_MSG(w >= 3, "volume key only %d cells wide at %dx%d", w, panes[i].w,
                     panes[i].h);

        s_deck_vol = -1;
        LS_CHECK(deck_press(&panel, &view, 0, LS_RADIO_PART_UP, NULL));
        LS_EQ_INT(s_deck_vol, 55);
        LS_CHECK(deck_press(&panel, &view, 0, LS_RADIO_PART_DOWN, NULL));
        LS_EQ_INT(s_deck_vol, 45);

        if (two) {
            s_deck_sql = -1;
            LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_UP, NULL));
            LS_EQ_INT(s_deck_sql, 32);
            LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_DOWN, NULL));
            LS_EQ_INT(s_deck_sql, 28);
        }

        /* And a tap on a card is never a tap on the bar underneath it. */
        LS_CHECK(!panel.lists && !panel.scan_choice);
    }
    ls_numpad_close();
}

/* THE TRAVEL SETS AND THE HEADER TYPES, AND THEY DO NOT OVERLAP.

   The first cut handed the value field the bar's rows as well, so a tap meant
   for the slider opened the keypad - exactly what separate targets exist to
   prevent. Press each card's travel at its left end, its middle and its right
   end and check the value that lands, in the card's own range; then press the
   header and check that THAT is what types. */
LS_CASE(each_card_travel_sets_its_own_range_and_never_opens_the_keypad)
{
    scan_engine_stop();
    scan_channels_clear();
    scan_engine_set_hang_ms(3000);
    scan_engine_set_threshold_pct(50);
    ls_radio_panel_t panel = {.focus = -1};
    ls_radio_view_t view = deck_view(true);
    const tui_rect pane = {1, 2, 46, 63};
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    ls_numpad_close();

    for (int card = 0; card < 4; card++) {
        int bx, by, bw, bh, vx, vy, vw, vh;
        const bool strip = card >= 2;           /* set once a month: sideways, under the one slider */
        if (strip) {
            const tui_rect wide = {1, 2, 113, 29};
            for (int i = 0; i < 2; i++) {
                fresh();
                grid_for(wide);
                ls_radio_panel_draw(&panel, &view, &g_sf, wide);
                if (!i) {
                    LS_CHECK(find_text(card == 2 ? "HANG" : "OPEN AT", &vx, &vy));
                    ls_radio_panel_touch(&panel, &view, vx + 1, vy);
                }
            }
        }
        LS_CHECK_MSG(ls_radio_panel_control_rect(card, LS_RADIO_PART_BAR,
                                                 &bx, &by, &bw, &bh),
                     "card %d has no travel to press", card);
        LS_CHECK_MSG(ls_radio_panel_control_rect(card, LS_RADIO_PART_VALUE,
                                                 &vx, &vy, &vw, &vh),
                     "card %d has no number to type", card);
        if (!strip) LS_EQ_INT(vh, 1);
        if (!strip) LS_CHECK_MSG(by > vy, "card %d: the travel is on the header row", card);
        LS_CHECK_MSG(bh >= 1 && bw >= 8, "card %d travel is %dx%d", card, bw, bh);

        const int at[3] = {bx, bx + (bw - 1) / 2, bx + bw - 1};
        const char *where[3] = {"left", "middle", "right"};
        int seen[3];
        for (int i = 0; i < 3; i++) {
            s_deck_vol = s_deck_sql = -1;
            ls_radio_panel_touch(&panel, &view, at[i], by + bh / 2);
            LS_CHECK_MSG(!ls_numpad_active(), "card %d: the %s of the travel typed",
                         card, where[i]);
            seen[i] = card == 0 ? s_deck_vol
                    : card == 1 ? s_deck_sql
                    : card == 2 ? scan_engine_get_hang_ms()
                                : scan_engine_get_threshold_pct();
        }
        const int lo = card == 3 ? 1 : 0;
        const int hi = card == 2 ? 30000 : 100;
        LS_CHECK_MSG(seen[0] == lo, "card %d left gave %d, want %d", card, seen[0], lo);
        LS_CHECK_MSG(seen[2] == hi, "card %d right gave %d, want %d", card, seen[2], hi);
        LS_CHECK_MSG(seen[1] > lo && seen[1] < hi, "card %d middle gave %d", card,
                     seen[1]);
        if (card == 2)
            LS_CHECK_MSG(seen[1] % 500 == 0, "hang landed off its half second: %d",
                         seen[1]);

        ls_radio_panel_touch(&panel, &view, vx + vw / 2, vy);
        LS_CHECK_MSG(ls_numpad_active(), "card %d header did not open exact entry", card);
        ls_numpad_close();
    }
}

/* A control the screen cannot set has no travel to press and no number to
   type: it is drawn unavailable and it stays that way under a thumb. */
LS_CASE(a_card_without_a_setter_offers_no_slider_and_no_entry)
{
    scan_engine_stop();
    scan_channels_clear();
    ls_radio_panel_t panel = {.focus = -1};
    ls_radio_view_t view = deck_view(false);
    const tui_rect pane = {1, 2, 46, 63};
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    ls_numpad_close();

    LS_CHECK(!ls_radio_panel_control_rect(0, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL));
    LS_CHECK(!ls_radio_panel_control_rect(1, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL));

    ls_radio_view_t mute = deck_view(true);
    mute.has_squelch = false;
    mute.set_squelch_pct = NULL;
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &mute, &g_sf, pane);
    /* 2026-10-19: no squelch, no SQUELCH card at all (P25 gates on sync);
       the volume has the deck to itself, and no other level takes its place. */
    int x, y;
    LS_CHECK(ls_radio_panel_control_rect(0, LS_RADIO_PART_UP, NULL, NULL, NULL, NULL));
    LS_CHECK(!ls_radio_panel_control_rect(1, LS_RADIO_PART_UP, NULL, NULL, NULL, NULL));
    for (int c = 0; c < 4; c++) {
        int vx, vy;
        if (!ls_radio_panel_control_rect(c, LS_RADIO_PART_VALUE, &vx, &vy, NULL, NULL)) continue;
        LS_CHECK(!(g_back[vy * W + vx + 1].ch == 'S' && g_back[vy * W + vx + 2].ch == 'Q'));
    }
    LS_CHECK(!find_text("SQUELCH", &x, &y));
}

/* The same two targets, in the panes where the deck has least room. */
LS_CASE(the_compact_and_landscape_decks_keep_the_targets_apart)
{
    const tui_rect panes[] = {{0, 5, 34, 41}, {0, 2, 79, 17}};
    for (unsigned i = 0; i < sizeof(panes) / sizeof(panes[0]); i++) {
        scan_engine_stop();
        scan_channels_clear();
        ls_radio_panel_t panel = {.focus = -1};
        ls_radio_view_t view = deck_view(true);
        fresh();
        grid_for(panes[i]);
        ls_radio_panel_draw(&panel, &view, &g_sf, panes[i]);
        ls_numpad_close();
        LS_EQ_INT(escaped(panes[i]), 0);

        for (int card = 0; card < 2; card++) {
            int vx, vy, vw, vh;
            if (card && !ls_radio_panel_control_rect(card, LS_RADIO_PART_VALUE, NULL, NULL, NULL, NULL)) continue;
            LS_CHECK_MSG(ls_radio_panel_control_rect(card, LS_RADIO_PART_VALUE,
                                                     &vx, &vy, &vw, &vh),
                         "no number on card %d at %dx%d", card, panes[i].w, panes[i].h);
            LS_EQ_INT(vh, 1);
            int bx, by, bw, bh;
            if (ls_radio_panel_control_rect(card, LS_RADIO_PART_BAR, &bx, &by, &bw, &bh)) {
                LS_CHECK_MSG(by > vy || bx >= vx + vw,
                             "card %d travel overlaps its number at %dx%d", card,
                             panes[i].w, panes[i].h);
                s_deck_vol = s_deck_sql = -1;
                ls_radio_panel_touch(&panel, &view, bx, by + bh / 2);
                LS_CHECK_MSG(!ls_numpad_active(), "the travel typed at %dx%d",
                             panes[i].w, panes[i].h);
                LS_EQ_INT(card == 0 ? s_deck_vol : s_deck_sql, 0);
            }
            ls_radio_panel_touch(&panel, &view, vx + vw / 2, vy);
            LS_CHECK_MSG(ls_numpad_active(), "card %d number did not type at %dx%d",
                         card, panes[i].w, panes[i].h);
            ls_numpad_close();
            int kx, ky, kw, kh;
            LS_CHECK(ls_radio_panel_control_rect(card, LS_RADIO_PART_UP, &kx, &ky, &kw, &kh));
            s_deck_vol = s_deck_sql = -1;
            ls_radio_panel_touch(&panel, &view, kx + kw / 2, ky + kh / 2);
            LS_CHECK(card == 0 ? s_deck_vol >= 0 : s_deck_sql >= 0);
        }
    }
}

/* Sideways all four levels are there with one slider between them, and over
   them is where the scan stopped: a bar a frequency, a tap for its figures,
   and SAVE for one that is no channel yet. The keyboard takes - and + away. */
extern void lssim_scan_stops(const scan_stop_t *s, int n);
LS_CASE(the_sideways_scanner_has_every_level_and_shows_where_it_stopped)
{
    extern void ls_shim_keypad(int present);
    const tui_rect pane = {1, 2, 113, 29};
    ls_radio_view_t view = deck_view(true);
    int x, y, w, h;
    ls_numpad_close();
    ls_shim_keypad(0);
    scan_engine_stop();
    scan_channels_clear();
    scan_engine_set_source(SCAN_SRC_BAND);
    scan_engine_set_band(150000000, 160000000, 12500);
    const scan_stop_t stops[] = {
        { 152000000, 9000, 4000, SCAN_MODE_NFM }, { 158000000, 7000, 2000, SCAN_MODE_NFM },
        { 158000000, 5000, 1500, SCAN_MODE_NFM }, { 158000000, 3000, 1000, SCAN_MODE_NFM },
        { 462000000, 1000, 9000, SCAN_MODE_NFM },              /* another band's */
    };
    lssim_scan_stops(NULL, 0);
    ls_radio_panel_t panel = {.focus = -1};
    #define SCAN_FRAME() do { fresh(); grid_for(pane); ls_radio_panel_draw(&panel, &view, &g_sf, pane); LS_EQ_INT(escaped(pane), 0); } while (0)
    SCAN_FRAME();
    LS_CHECK(find_text("STOPS  none yet", &x, &y));
    static const char *const NAME[4] = { "VOLUME", "SQUELCH", "HANG", "OPEN AT" };
    for (int i = 0; i < 4; i++) {
        LS_CHECK_MSG(find_text(NAME[i], &x, &y), "no %s sideways", NAME[i]);
        if (!ls_radio_panel_control_rect(i, LS_RADIO_PART_BAR, NULL, NULL, NULL, NULL)) {
            ls_radio_panel_touch(&panel, &view, x + 1, y);
            SCAN_FRAME();
        }
        LS_CHECK_MSG(ls_radio_panel_control_rect(i, LS_RADIO_PART_BAR, &x, &y, &w, &h), "%s has no slider", NAME[i]);
        LS_CHECK_MSG(w >= 40, "%s slider is %d wide", NAME[i], w);
        LS_CHECK(ls_radio_panel_control_rect(i, LS_RADIO_PART_UP, NULL, NULL, &w, &h));
        LS_CHECK_MSG(w >= 3 && h >= 3, "%s + is %dx%d", NAME[i], w, h);
    }

    lssim_scan_stops(stops, 5);
    SCAN_FRAME();
    LS_CHECK(find_text("152.0000", &x, &y) && find_text("1 stop, 4.0 s", &x, &y));
    LS_CHECK(!find_text("462.0000", &x, &y));
    int tall = 0, at = -1;
    for (int c = 0; c < s_grid_cols; c++) {
        int n = 0;
        for (int r = y + 1; r < y + 12 && r < H; r++) n += g_back[r * W + c].ch == '|' || g_back[r * W + c].ch == '^';
        if (n > tall && c > pane.x + pane.w / 2) { tall = n; at = c; }
    }
    LS_CHECK_MSG(tall >= 2, "the tallest bar is %d rows", tall);
    int row = y + 1;
    while (row < H - 1 && g_back[row * W + at].ch != '|') row++;
    ls_radio_panel_touch(&panel, &view, at, row);
    SCAN_FRAME();
    LS_CHECK(find_text("158.0000", &x, &y) && find_text("3 stops, 4.5 s", &x, &y));
    LS_CHECK(find_text("SAVE", &x, &y));
    ls_radio_panel_touch(&panel, &view, x + 1, y);
    LS_EQ_INT(scan_channels_count(), 1);
    LS_CHECK(scan_channel_get(0) && scan_channel_get(0)->freq_hz == 158000000 && scan_channel_get(0)->mode == SCAN_MODE_NFM);
    SCAN_FRAME();
    LS_CHECK(!find_text("SAVE", &x, &y));

    ls_shim_keypad(1);
    SCAN_FRAME();
    int bars = 0;
    for (int i = 0; i < 4; i++) {
        LS_CHECK(!ls_radio_panel_control_rect(i, LS_RADIO_PART_UP, NULL, NULL, NULL, NULL));
        if (ls_radio_panel_control_rect(i, LS_RADIO_PART_BAR, NULL, NULL, NULL, &h)) { bars++; LS_EQ_INT(h, 2); }
    }
    LS_EQ_INT(bars, 1);
    #undef SCAN_FRAME
    ls_shim_keypad(-1);
    lssim_scan_stops(NULL, 0);
    scan_channels_clear();
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    scan_engine_set_band(150000000, 162000000, 12500);
}

/* The meter's gate row is a slider; the value field is exact entry. They are
   different targets on purpose, so setting a number never happens by accident
   and dragging never opens a keypad. */
LS_CASE(the_gate_row_slides_and_the_value_field_types)
{
    scan_engine_stop();
    scan_channels_clear();
    ls_radio_panel_t panel = {.focus = -1};
    ls_radio_view_t view = deck_view(true);
    const tui_rect pane = {1, 2, 46, 63};
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &view, &g_sf, pane);

    int x, y, w, h;
    LS_CHECK(ls_radio_panel_control_rect(LS_RADIO_CARD_GATE, LS_RADIO_PART_DOWN,
                                         &x, &y, &w, &h));
    LS_CHECK_MSG(w >= 8, "the gate slider is only %d cells wide", w);
    s_deck_sql = -1;
    ls_numpad_close();
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_EQ_INT(s_deck_sql, 0);
    LS_CHECK_MSG(!ls_numpad_active(), "the slider opened a keypad");
    ls_radio_panel_touch(&panel, &view, x + w - 1, y);
    LS_EQ_INT(s_deck_sql, 100);
    ls_radio_panel_touch(&panel, &view, x + (w - 1) / 2, y);
    LS_CHECK_MSG(s_deck_sql > 40 && s_deck_sql < 60, "the middle of the slider gave %d",
                 s_deck_sql);
    LS_CHECK(!ls_numpad_active());

    /* The value field, which is a different place, types one instead. */
    LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_VALUE, NULL));
    LS_CHECK_MSG(ls_numpad_active(), "the squelch value did not open exact entry");
    ls_numpad_close();
    LS_CHECK(deck_press(&panel, &view, 0, LS_RADIO_PART_VALUE, NULL));
    LS_CHECK(ls_numpad_active());
    ls_numpad_close();
}

/* The scanner's own settings are on the deck too, and they reach the engine
   without going through any screen. */
LS_CASE(the_deck_sets_the_hang_time_and_the_threshold_on_the_engine)
{
    scan_engine_stop();
    scan_channels_clear();
    scan_engine_set_hang_ms(3000);
    scan_engine_set_threshold_pct(10);
    ls_radio_panel_t panel = {.focus = -1};
    ls_radio_view_t view = deck_view(true);
    const tui_rect pane = {1, 2, 113, 29};      /* sideways; upright they are in SETUP */
    int x, y;
    #define PICK(name) do { for (int i = 0; i < 2; i++) { fresh(); grid_for(pane); ls_radio_panel_draw(&panel, &view, &g_sf, pane); \
        if (!i) { LS_CHECK(find_text(name, &x, &y)); ls_radio_panel_touch(&panel, &view, x + 1, y); } } } while (0)
    PICK("HANG");
    LS_CHECK(deck_press(&panel, &view, 2, LS_RADIO_PART_UP, NULL));
    LS_EQ_INT(scan_engine_get_hang_ms(), 3500);
    LS_CHECK(deck_press(&panel, &view, 2, LS_RADIO_PART_DOWN, NULL));
    LS_EQ_INT(scan_engine_get_hang_ms(), 3000);
    PICK("OPEN AT");
    #undef PICK
    LS_CHECK(deck_press(&panel, &view, 3, LS_RADIO_PART_UP, NULL));
    LS_EQ_INT(scan_engine_get_threshold_pct(), 12);
    LS_CHECK(deck_press(&panel, &view, 3, LS_RADIO_PART_VALUE, NULL));
    LS_CHECK(ls_numpad_active());
    ls_numpad_close();
}

/* A screen that has not handed over its setters is still driven by the deck,
   through the quick controls it already answers. The panel never ends up with
   a key a thumb can press and nothing behind it. */
LS_CASE(a_deck_without_setters_falls_back_to_the_screens_own_keys)
{
    scan_engine_stop();
    scan_channels_clear();
    ls_radio_panel_t panel = {.focus = -1};
    ls_radio_view_t view = deck_view(false);
    const tui_rect pane = {1, 2, 46, 63};
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &view, &g_sf, pane);

    char key = 0;
    LS_CHECK(deck_press(&panel, &view, 0, LS_RADIO_PART_UP, &key));
    LS_EQ_INT(key, '+');
    LS_CHECK(deck_press(&panel, &view, 0, LS_RADIO_PART_DOWN, &key));
    LS_EQ_INT(key, '-');
    LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_UP, &key));
    LS_EQ_INT(key, 's');
    LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_DOWN, &key));
    LS_EQ_INT(key, 'a');
    LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_VALUE, &key));
    LS_EQ_INT(key, 'Q');
    LS_CHECK_MSG(!ls_numpad_active(), "the panel typed into a receiver it cannot set");
}

/* SETUP is where the rest of the scanner lives, and it is on the bar in both
   postures with the primary verbs still beside it. */
LS_CASE(setup_opens_the_scanner_options_and_the_primary_verbs_stay)
{
    const tui_rect panes[] = {{1, 2, 46, 63}, {0, 5, 34, 41}, {0, 2, 79, 17}};
    for (unsigned i = 0; i < sizeof(panes) / sizeof(panes[0]); i++) {
        scan_engine_stop();
        scan_channels_clear();
        ls_radio_panel_t panel = {.focus = -1};
        ls_radio_view_t view = deck_view(true);
        fresh();
        grid_for(panes[i]);
        ls_radio_panel_draw(&panel, &view, &g_sf, panes[i]);

        int x, y;
        LS_CHECK_MSG(find_text("SCAN", &x, &y), "no SCAN at %dx%d", panes[i].w,
                     panes[i].h);
        LS_CHECK_MSG(find_text("LISTS", &x, &y), "no LISTS at %dx%d", panes[i].w,
                     panes[i].h);
        LS_CHECK_MSG(find_text("SETUP", &x, &y), "no SETUP at %dx%d", panes[i].w,
                     panes[i].h);
        ls_picker_close();
        ls_opt_close();
        LS_CHECK(!ls_picker_active());
        ls_radio_panel_touch(&panel, &view, x, y);
        LS_CHECK_MSG(ls_picker_active(), "SETUP opened nothing at %dx%d", panes[i].w,
                     panes[i].h);
        ls_opt_close();

        /* And the keyboard reaches it by the letter the button wears. */
        ls_radio_panel_key(&panel, &view, LS_TK_CHAR, 'c');
        LS_CHECK(ls_picker_active());
        ls_opt_close();
    }
}

/* While a scan runs the list stays in view and the deck keeps the controls a
   scan needs; the primary verbs are still the bar. */
LS_CASE(a_running_scan_keeps_its_list_its_volume_and_its_squelch_on_screen)
{
    scan_channels_clear();
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    scan_channel_add("WX1", 162550000, SCAN_MODE_NFM, 0);
    scan_channel_add("WX2", 162400000, SCAN_MODE_NFM, 0);
    scan_engine_start();
    ls_radio_panel_t panel = {.focus = -1};
    ls_radio_view_t view = deck_view(true);
    const tui_rect pane = {1, 2, 46, 63};
    fresh();
    grid_for(pane);
    ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_EQ_INT(escaped(pane), 0);

    int x, y;
    LS_CHECK(find_text("SCAN LIST", &x, &y));
    LS_CHECK(find_text("162.5500", &x, &y));
    LS_CHECK(find_text("STOP", &x, &y));
    LS_CHECK(find_text("HOLD", &x, &y));
    s_deck_vol = -1;
    LS_CHECK(deck_press(&panel, &view, 0, LS_RADIO_PART_UP, NULL));
    LS_EQ_INT(s_deck_vol, 55);
    LS_CHECK_MSG(scan_engine_active(), "turning the volume up stopped the scan");

    s_deck_sql = -1;
    LS_CHECK(deck_press(&panel, &view, 1, LS_RADIO_PART_DOWN, NULL));
    LS_EQ_INT(s_deck_sql, 28);
    LS_CHECK_MSG(scan_engine_active(), "moving the squelch stopped the scan");
    scan_engine_stop();
    scan_channels_clear();
}

LS_CASE(compact_waterfall_labels_leave_room_for_their_shortcuts)
{
    ls_shim_keypad(1);
    fresh();
    grid_for((tui_rect){0,2,79,17});
    ls_btn_t buttons[] = {{"DETAIL", "shade", 'f', false, false},
                          {"CNTRST", "soft", 'c', false, false}};
    tui_rect bar = {2, 3, 20, 2};
    ls_btn_bar(&g_sf, bar, buttons, 2, -1);
    LS_CHECK(diag_has(bar, "DETAIL f"));
    LS_CHECK(diag_has(bar, "CNTRST c"));
    LS_EQ_INT(ls_btn_shortcut('f', 0), 0);
    LS_EQ_INT(ls_btn_shortcut('c', 0), 1);
    ls_shim_keypad(-1);
}

LS_CASE(fm_dashboard_bank_swap_uses_hz_and_squelch_opens_an_editor)
{
    ls_action_register("fm.freq_hz","i",LS_CAP_TUNE,fm_test_freq,"Frequency");
    FM.mode=FM_MODE_LISTEN;FM.freq_hz=154785000;
    ls_scr_fm.enter();
    /* The screen opens on the receiver now rather than on the shared scan
       panel, so the A/B swap is reached by going to RADIO first. '0' is the
       tab's own key. On the detail pages 'a' nudges squelch instead, which
       is a different view and not a clash. */
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR,'0'));
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR,'a'));
    LS_EQ_INT(s_fm_tuned_hz,152600000);
    FM.freq_hz=152600000;
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR,'a'));
    LS_EQ_INT(s_fm_tuned_hz,154785000);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR,'q'));
    LS_CHECK(ls_numpad_active());
    ls_numpad_close();
}

LS_CASE(scan_rail_separates_saved_channels_from_frequency_steps)
{
    /* 2026-10-19: no choice page. LIST and BAND are rail keys that stay
       chosen; the big key starts whichever is lit, in one tap. */
    scan_engine_stop();scan_engine_set_source(SCAN_SRC_CHANNELS);
    scan_engine_set_band(150000000,162000000,12500);
    ls_radio_panel_t panel={.focus=-1};
    ls_radio_view_t view={.mode="P25"};
    tui_rect pane={1,2,46,63};fresh();grid_for(pane);
    ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    int x,y;LS_CHECK(find_text("LIST 0",&x,&y));
    LS_CHECK(find_text("BAND",&x,&y));
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_EQ_INT(scan_engine_get_source(),SCAN_SRC_BAND);
    LS_CHECK(!scan_engine_active());
    fresh();ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    LS_CHECK(find_text("SCAN 150.0-162.0 MHz",&x,&y));
    LS_CHECK(find_text("LIST 0",&x,&y));
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_EQ_INT(scan_engine_get_source(),SCAN_SRC_CHANNELS);
    /* An empty list is not a dead key: it says so and sweeps the band. */
    fresh();ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    LS_CHECK(find_text("list empty",&x,&y));
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_CHECK(scan_engine_active());
    LS_EQ_INT(scan_engine_get_source(),SCAN_SRC_BAND);
    fresh();ls_radio_panel_draw(&panel,&view,&g_sf,pane);
    LS_CHECK(find_text("STOP",&x,&y));
    ls_radio_panel_touch(&panel,&view,x,y);
    LS_CHECK(!scan_engine_active());
}
/* READ off its menu listens at once; these cases start from a page that does not. */
static bool read_page(const ls_tui_screen_t *scr)
{
    if(!scr->key(LS_TK_CHAR,'1'))return false;
    LS_CHECK(rec_watch_enabled());
    fresh();scr->draw(&g_sf,tui_rect_make(1,2,46,63));      /* a key belongs to the page that is drawn */
    return !rec_watch_enabled() || scr->key(LS_TK_CHAR,'w');
}

/* The band presets are a raster as much as a range. A band scan steps from its
   start, so a start that is not a multiple of the step puts every channel off
   centre: 154.785 is 2.5 kHz off a 12.5 kHz grid from 150.000. */
LS_CASE(band_presets_sit_on_the_channel_lattice_and_cover_vhf_noaa_and_uhf)
{
    scan_engine_stop();scan_engine_set_source(SCAN_SRC_BAND);
    scan_engine_set_band(150000000,162600000,7500);
    ls_radio_panel_t panel={.focus=-1,.lists=true};
    ls_radio_view_t view={.mode="NFM",.fm=true};
    uint32_t lo[8],hi[8],step[8];int n=0;
    bool vhf=false,wx=false,uhf=false,exact=false;
    do{
        ls_radio_panel_key(&panel,&view,LS_TK_CHAR,'r');
        LS_CHECK(n<8);
        scan_engine_get_band(&lo[n],&hi[n],&step[n]);
        LS_CHECK(step[n]>0);LS_EQ_INT(lo[n]%step[n],0);
        if(lo[n]<=136010000&&hi[n]>=174000000)vhf=true;
        if(lo[n]<=162400000&&hi[n]>=162550000)wx=true;
        if(lo[n]<=450000000&&hi[n]>=470000000)uhf=true;
        if(lo[n]<=154785000&&hi[n]>=154785000&&(154785000-lo[n])%step[n]==0)exact=true;
        n++;
    }while(!(lo[n-1]==150000000&&hi[n-1]==162600000));
    LS_CHECK(vhf);LS_CHECK(wx);LS_CHECK(uhf);LS_CHECK(exact);
    LS_EQ_INT(n,6);
    /* NOAA lands exactly on its own preset: 7 channels, 25 kHz apart. */
    bool noaa=false;
    for(int i=0;i<n;i++)if(lo[i]==162400000&&hi[i]==162550000&&step[i]==25000)noaa=true;
    LS_CHECK(noaa);
    /* 7.5 kHz is one of the steps SETUP's Band step offers, after 6.25. */
    const ls_opt_ctx_t *ctx = ls_scan_options(true, -1);
    bool found = false;
    for (int i = 0; i < ctx->n; i++)
        if (!strcmp(ctx->opt[i].label, "Band step")) {
            for (int k = 0; k + 1 < ctx->opt[i].n; k++)
                if (!strcmp(ctx->opt[i].names[k], "6.25 k") &&
                    !strcmp(ctx->opt[i].names[k + 1], "7.5 k")) found = true;
        }
    LS_CHECK(found);
}

/* A MENU, AND ONE JOB A PAGE.

   The screen had six tabs, one per job, then three places with eight keys
   on the first of them. It opens on a menu of five large items now - READ,
   RECORD RAW, SAVED, FREQUENCY ANALYZER, SETTINGS - and each page behind
   one carries BACK, at most a couple of keys of its own and one primary
   key. LEARN runs on READ, the sweep and CATCH share the analyzer, and the
   analyzer's answer is LISTEN HERE. A capture or a file opens onto a page
   of its own. Checked by drawing, because the drawing is what the operator
   presses. */
/* What the screen says of itself, for the cases that hold the layout to its
   rules: the page in front (0 the menu, 1 READ, 2 RECORD RAW, 3 SAVED,
   4 the analyzer, 5 a capture, 6 a file, 7 the recorder's full view), the
   controls on it beside BACK, the chart the analyzer drew and its name, and
   whether anything the screen started still holds the radio. */
int ls_scr_subghz_page(void);
int ls_scr_subghz_controls(void);
int ls_scr_subghz_chart_drawn(void);
const char *ls_scr_subghz_chart_label(void);
bool ls_scr_subghz_holds_radio(void);
/* The app as it opens: on its menu. */
static void subghz_menu(void)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_RTL);
    rec_watch_scan_stop();
    ls_scr_subghz.enter();
}
/* READ, which is the menu's first item. */
static void subghz_home(void)
{
    subghz_menu();
    read_page(&ls_scr_subghz);
}
static void subghz_draw(tui_rect pane){fresh();grid_for(pane);ls_scr_subghz.draw(&g_sf,pane);}
/* A page change sweeps a column across the new page for twelve frames;
   settled, the page is what is left. */
static void subghz_settle(tui_rect pane){for(int i=0;i<14;i++)subghz_draw(pane);}
/* The lowest place a text is drawn. A page's primary key is the bar along
   the bottom of a portrait pane, under a hint line that may name it too. */
static bool find_text_last(const char *text,int *col,int *row)
{
    const int n=(int)strlen(text);
    for(int y=H-1;y>=0;y--)
        for(int x=W-n;x>=0;x--) {
            int k=0;
            while(k<n && g_back[y*W+x+k].ch==text[k])k++;
            if(k==n){*col=x;*row=y;return true;}
        }
    return false;
}
/* A key's label is a word by itself: DETECT the key, not the DETECTED in
   the banner's count or the DETECTIONS list the analyzer is for. */
static bool find_word(const char *text)
{
    const int n=(int)strlen(text);
    for(int y=0;y<H;y++)
        for(int x=0;x+n<=W;x++) {
            int k=0;
            while(k<n && g_back[y*W+x+k].ch==text[k])k++;
            if(k<n)continue;
            const char before=x?(char)g_back[y*W+x-1].ch:' ';
            const char after=x+n<W?(char)g_back[y*W+x+n].ch:' ';
            if(!(before>='A' && before<='Z') && !(after>='A' && after<='Z'))return true;
        }
    return false;
}
/* Every row the menu's SETTINGS card lists, in this order; a page's own
   SETTINGS key lists the ones for that page. CATCH's own rows follow where
   the build has CATCH. */
int ls_scr_subghz_option_row(const char *label);
static const char *const SG_SETTING[]={"Radio","Frequency","TX power","TX limits","After send","Modulation",
    "Capture setup","LEARN a remote","Learn for","Undo LEARN","Apply last LEARN","Pulse inspector",
    "List legend","Detect threshold","When found","Analyzer chart","Chart colour","Mesh alerts",
    "Recorder view","Save to FREQS"};
#define SG_SETTINGS ((int)(sizeof(SG_SETTING)/sizeof(SG_SETTING[0])))
/* Open SETTINGS if it is not up, put the cursor on a row and draw the list,
   so the row can be read, stepped or tapped. False when it is not there. */
static bool find_text_below(const char *over,const char *text,int *col,int *row)
{
    int ox,oy;
    if(!find_text(over,&ox,&oy))return false;
    const int n=(int)strlen(text);
    for(int y=oy+1;y<g_sf.h;y++)for(int x=0;x+n<=g_sf.w;x++) {
        int i=0;
        while(i<n && tolower((unsigned char)g_back[y*W+x+i].ch)==tolower((unsigned char)text[i]))i++;
        if(i==n) { *col=x;*row=y;return true; }
    }
    return false;
}
static bool subghz_setting(const char *label,tui_rect pane,int *x,int *y)
{
    if(!ls_picker_active())ls_scr_subghz.key(LS_TK_CHAR,'o');
    if(!ls_picker_active())return false;
    if(ls_scr_subghz_option_row(label)<0)return false;
    picker_find(label);
    fresh();ls_picker_draw(&g_sf,pane);
    /* A narrow key has the short words; what was typed is in the title. */
    char word[24],typed[20];
    snprintf(typed,sizeof(typed),"/%.15s",label);
    snprintf(word,sizeof(word),"%.*s",(int)strcspn(label," "),label);
    if(find_text_below(typed,label,x,y))return true;
    if(find_text_below(typed,word,x,y))return true;
    const char *last=strrchr(label,' ');
    return last && find_text_below(typed,last+1,x,y);
}

void rec_watch_sim_hits(int n);
void rec_watch_sim_learn_pending(bool pending);
void rec_watch_sim_result(bool learn,const char *result);
void rec_watch_sim_finger(bool down,int sc,int sr,int c,int r);
void rec_watch_sim_catch(uint32_t hz);
void rec_watch_sim_iq_done(const char *result);
void rec_watch_sim_learn_lingers(bool on);
void rec_watch_sim_iq_refuse(bool on);
void ls_exp_fake_lora_chip(ls_lora_chip_t chip);
LS_CASE(subghz_gate_colours_and_legend_follow_the_adjustable_threshold)
{
    subghz_home();tui_rect pane={1,2,96,35};int x,y;
    ls_scr_subghz.key(LS_TK_CHAR,'4');
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));LS_CHECK(rec_watch_scan_busy());
    rec_watch_scan_set_threshold(30);subghz_draw(pane);
    if(!find_text("+25",&x,&y)){ls_scr_subghz.key(LS_TK_CHAR,'v');subghz_draw(pane);}
    LS_CHECK(find_text("+25",&x,&y));
    LS_EQ_INT(g_back[y*W+x-1].attr,TUI_ATTR(TUI_BLUE|TUI_BRIGHT,TUI_BLACK));
    LS_CHECK(find_text("gate",&x,&y));
    LS_EQ_INT(g_back[y*W+x-1].attr,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    rec_watch_scan_set_threshold(12);subghz_draw(pane);
    LS_CHECK(find_text("+25",&x,&y));
    LS_EQ_INT(g_back[y*W+x-1].attr,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    rec_watch_scan_stop();ls_scr_subghz.leave();
}
LS_CASE(subghz_keyboard_and_touch_reach_overflow_detections)
{
    subghz_home();tui_rect pane={1,2,96,35};int x,y;
    ls_scr_subghz.key(LS_TK_CHAR,'4');rec_watch_sim_hits(32);subghz_draw(pane);
    for(int i=0;i<31;i++)ls_scr_subghz.key(LS_TK_DOWN,0);
    subghz_draw(pane);LS_CHECK(find_text("433.3100",&x,&y));
    ls_scr_subghz.key(LS_TK_ENTER,0);LS_CHECK(ls_picker_active());
    fresh();ls_picker_panel(&g_sf,pane);LS_CHECK(find_text("LISTEN",&x,&y));
    ls_picker_close();subghz_draw(pane);
    for(int i=0;i<32 && !find_text("433.0000",&x,&y);i++) {
        LS_CHECK(find_text("PREV",&x,&y));ls_scr_subghz.touch(x,y);subghz_draw(pane);
    }
    LS_CHECK(find_text("433.0000",&x,&y));
    for(int i=0;i<32 && !find_text("433.3100",&x,&y);i++) {
        LS_CHECK(find_text("NEXT",&x,&y));ls_scr_subghz.touch(x,y);subghz_draw(pane);
    }
    LS_CHECK(find_text("433.3100",&x,&y));ls_scr_subghz.leave();rec_watch_sim_hits(2);
}
LS_CASE(subghz_options_gate_has_bounded_arrow_steps)
{
    subghz_home();tui_rect pane={1,2,46,63};int x,y;
    ls_scr_subghz.key(LS_TK_CHAR,'4');subghz_draw(pane);
    rec_watch_scan_set_threshold(12);
    LS_CHECK(subghz_setting("Detect threshold",pane,&x,&y));
    ls_picker_key(LS_TK_RIGHT,0);LS_EQ_INT(rec_watch_scan_threshold(),13);
    ls_picker_key(LS_TK_LEFT,0);LS_EQ_INT(rec_watch_scan_threshold(),12);
    rec_watch_scan_set_threshold(REC_SCAN_DETECT_MAX);ls_picker_key(LS_TK_RIGHT,0);
    LS_EQ_INT(rec_watch_scan_threshold(),REC_SCAN_DETECT_MAX);
    rec_watch_scan_set_threshold(12);ls_opt_close();ls_scr_subghz.leave();
}
/* LEARN runs on READ, and is asked for from SETTINGS or by L - it is not a
   key on the page. The receiver steps aside, the banner counts down and
   says what to do, READ stays in front with its list and its one key
   reading STOP, and the end puts what was measured into the receiver - with
   the old setup kept for Z - and gives the receiver back. */
LS_CASE(subghz_learn_runs_on_read_and_applies_with_an_undo)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    LS_CHECK(read_page(&ls_scr_subghz));
    tui_rect pane={1,2,46,63};int x,y;
    const rec_fsk_mod_t was={4800,25000,0x2DD42DD4u,32,59};
    rec_watch_fsk_set(&was);
    subghz_settle(pane);
    LS_CHECK(!find_text("LEARN",&x,&y));             /* no key for it here */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    rec_watch_sim_learn_pending(true);
    /* SETTINGS > LEARN a remote starts it and gets out of the way. */
    LS_CHECK(subghz_setting("LEARN a remote",pane,&x,&y));
    LS_CHECK(ls_picker_touch(x,y));
    LS_CHECK(!ls_picker_active());
    LS_CHECK(rec_watch_learn_busy());
    LS_CHECK(!rec_watch_enabled());                  /* it took the radio */
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(find_text("READ /",&x,&y));             /* and READ stayed   */
    LS_CHECK(find_text("#1",&x,&y));
    LS_CHECK(find_text("LEARNING",&x,&y));
    LS_CHECK(find_text("30s",&x,&y));
    LS_CHECK(find_text("Press the remote",&x,&y));
    LS_CHECK(find_text("STOP",&x,&y));               /* the one key stops it */
    LS_CHECK(!find_text("START",&x,&y));
    LS_CHECK(!find_text("APPLY",&x,&y));
    /* It ends, and what it heard is in force with nothing more pressed. */
    rec_watch_sim_result(true,"Learn: 2400 baud, sync D391D391, 76% confident");
    subghz_draw(pane);
    rec_fsk_mod_t now;rec_watch_fsk_get(&now);
    LS_EQ_INT(now.bitrate,2400);
    LS_EQ_INT((long)now.sync_word,(long)0xD391D391u);
    LS_CHECK(rec_watch_enabled());                   /* the receiver is back */
    LS_CHECK(find_text("Learned 2400 bd",&x,&y));
    LS_CHECK(find_text("76%",&x,&y));
    LS_CHECK(find_text("Z undo",&x,&y));
    /* A tap on the toast is the undo, and the receiver survives it. */
    LS_CHECK(ls_scr_subghz.touch(x,y));
    rec_watch_fsk_get(&now);
    LS_EQ_INT(now.bitrate,4800);
    LS_EQ_INT((long)now.sync_word,(long)0x2DD42DD4u);
    LS_CHECK(rec_watch_enabled());
    subghz_draw(pane);
    LS_CHECK(find_text("Back to 4800 bd",&x,&y));
    /* Z once more has nothing left to undo. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'z'));
    subghz_draw(pane);
    LS_CHECK(find_text("Nothing learned to undo",&x,&y));
    /* SETTINGS puts what was learned back, and then has its undo: the toast
       is gone by then, the rows are not. */
    static const char *const ROW[]={"Apply last LEARN","Undo LEARN"};
    for(int r=0;r<2;r++) {
        LS_CHECK_MSG(subghz_setting(ROW[r],pane,&x,&y),"SETTINGS has no %s row",ROW[r]);
        LS_CHECK(ls_picker_touch(x,y));
        ls_opt_close();ls_picker_close();
        rec_watch_fsk_get(&now);
        LS_EQ_INT(now.bitrate,r==0?2400:4800);
        LS_CHECK(rec_watch_enabled());
    }
    rec_watch_enable(false);
    rec_watch_sim_learn_pending(false);ls_scr_subghz.leave();rec_watch_select_source(REC_SOURCE_RTL);
}

/* A LEARN that hears nothing says so and changes nothing; L stops one
   early; and leaving the screen stops it. */
LS_CASE(subghz_learn_that_hears_nothing_says_so_and_changes_nothing)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    LS_CHECK(read_page(&ls_scr_subghz));
    tui_rect pane={1,2,96,35};int x,y;
    rec_fsk_mod_t before;rec_watch_fsk_get(&before);
    subghz_draw(pane);
    rec_watch_sim_learn_pending(true);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(rec_watch_learn_busy());
    subghz_draw(pane);
    LS_CHECK(find_text("STOP",&x,&y));
    rec_watch_sim_result(true,"Learn: mesh would not release the radio");
    subghz_draw(pane);
    LS_CHECK(find_text("mesh would not release",&x,&y));
    rec_fsk_mod_t after;rec_watch_fsk_get(&after);
    LS_EQ_INT(after.bitrate,before.bitrate);
    /* L again stops a running one, and it applies nothing. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));LS_CHECK(rec_watch_learn_busy());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));LS_CHECK(!rec_watch_learn_busy());
    subghz_draw(pane);
    rec_watch_fsk_get(&after);
    LS_EQ_INT(after.bitrate,before.bitrate);
    /* From the analyzer, L comes back to READ to do it. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),4);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(find_text("READ /",&x,&y));
    LS_CHECK(find_text("LEARNING",&x,&y));
    ls_scr_subghz.leave();
    LS_CHECK(!rec_watch_learn_busy());
    /* On a receiver that cannot demodulate FSK, L says which one to pick,
       and the row in SETTINGS says why it is greyed. */
    rec_watch_select_source(REC_SOURCE_RTL);ls_scr_subghz.enter();
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_draw(pane);
    LS_CHECK(!find_text("LEARN",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(!rec_watch_learn_busy());
    subghz_draw(pane);
    LS_CHECK(find_text("LEARN measures on the",&x,&y));
    LS_CHECK(subghz_setting("LEARN a remote",pane,&x,&y));
    LS_CHECK(find_text("LoRa radio only",&x,&y) || find_text("lora only",&x,&y));
    ls_opt_close();ls_picker_close();
    /* A sweep's refusal still reaches the analyzer's line. */
    ls_scr_subghz.key(LS_TK_CHAR,'4');
    rec_watch_sim_result(false,"Scan: the receiver refused that range");subghz_draw(pane);
    LS_CHECK(find_text("receiver refused",&x,&y));
    rec_watch_sim_learn_pending(false);ls_scr_subghz.leave();
}

/* LEARN pauses the receiver READ was running and gives it back when it
   ends - for as long as READ is in front. READ's session is the page's:
   going to the menu or leaving the app during a LEARN stops the LEARN and
   does not bring the receiver back, at once or when a slow stop finally
   lets go of the radio. */
LS_CASE(subghz_leaving_during_learn_stops_it_and_the_receiver_stays_off)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    LS_CHECK(read_page(&ls_scr_subghz));
    tui_rect pane={1,2,46,63};
    subghz_draw(pane);
    /* Staying on READ: stopped by L, the receiver it paused comes back. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    rec_watch_sim_learn_pending(true);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(!rec_watch_learn_busy());
    subghz_draw(pane);
    LS_CHECK(rec_watch_enabled());
    /* Leaving the app during one: both are stopped, and stay stopped. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    ls_scr_subghz.leave();
    LS_CHECK(!rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    LS_CHECK(!ls_scr_subghz_holds_radio());
    /* BACK to the menu is leaving READ too. */
    ls_scr_subghz.enter();
    LS_CHECK(read_page(&ls_scr_subghz));subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(pane);subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),0);
    LS_CHECK(!rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    LS_CHECK(!ls_scr_subghz_holds_radio());
    /* The stop takes a while: the receiver is still off when it ends. */
    LS_CHECK(read_page(&ls_scr_subghz));subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    rec_watch_sim_learn_lingers(true);
    ls_scr_subghz.leave();
    LS_CHECK(rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    rec_watch_sim_result(true,"Learn stopped");
    LS_CHECK(!rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    rec_watch_sim_learn_lingers(false);
    /* Re-entry after that starts nothing by itself. */
    ls_scr_subghz.enter();subghz_draw(pane);subghz_draw(pane);
    LS_CHECK(!rec_watch_enabled());
    LS_CHECK(read_page(&ls_scr_subghz));subghz_draw(pane);subghz_draw(pane);
    LS_CHECK(!rec_watch_enabled());
    /* A LEARN started with the receiver off leaves it off. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));LS_CHECK(rec_watch_learn_busy());
    ls_scr_subghz.leave();
    LS_CHECK(!rec_watch_learn_busy());LS_CHECK(!rec_watch_enabled());
    rec_watch_sim_learn_pending(false);rec_watch_select_source(REC_SOURCE_RTL);
}

LS_CASE(subghz_frequency_picker_keeps_read_listening_until_back)
{
    const rec_source_t source=rec_watch_source();
    const ls_lora_chip_t chip=ls_lora_chip();
    ls_exp_fake_lora_chip(LS_LORA_CHIP_LR20XX);
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    const uint32_t old=rec_get_freq();
    ls_scr_subghz.enter();
    tui_rect pane={1,2,46,63};
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'f'));
    LS_CHECK(ls_picker_active());
    ls_picker_select(3);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    subghz_draw(pane);
    LS_EQ_UINT(rec_get_freq(),915000000u);
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));
    LS_CHECK(!rec_watch_enabled());
    ls_scr_subghz.leave();
    rec_set_freq(old);
    rec_watch_select_source(source);
    ls_exp_fake_lora_chip(chip);
}

/* An I/Q RECORD the runtime refuses arms nothing, leaves a WATCH that was
   running as it found it, and says why without naming a band the radio may
   not have. READ's own receiver is not that WATCH: D from READ goes to
   RECORD RAW, and leaving READ stops what READ started. */
LS_CASE(subghz_refused_iq_record_keeps_watch)
{
    ls_exp_fake_lora_chip(LS_LORA_CHIP_LR20XX);
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    tui_rect pane={1,2,46,63};int x,y;
    /* A WATCH from outside the screen, running when RECORD RAW is opened. */
    LS_CHECK(rec_watch_enable(true));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_draw(pane);
    LS_CHECK(rec_watch_enabled());
    rec_watch_sim_iq_refuse(true);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(!rec_watch_iq_status(NULL,0));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),2);
    LS_CHECK(!find_text("RECORDING",&x,&y));
    LS_CHECK(!find_text("ARMED",&x,&y));
    LS_CHECK(find_text("I/Q: receiver busy",&x,&y));
    LS_CHECK(!find_text("150-1000",&x,&y));
    rec_watch_enable(false);
    /* From READ with its receiver on: D is RECORD RAW's key, so READ is
       left and its receiver stopped; the refusal is said there. */
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),2);
    LS_CHECK(!rec_watch_enabled());
    LS_CHECK(!rec_watch_iq_status(NULL,0));
    LS_CHECK(!ls_scr_subghz_holds_radio());
    LS_CHECK(find_text("I/Q: receiver busy",&x,&y));
    rec_watch_sim_iq_refuse(false);
    rec_watch_enable(false);
    ls_scr_subghz.leave();
    rec_watch_select_source(REC_SOURCE_RTL);
    ls_exp_fake_lora_chip(LS_LORA_CHIP_SX126X);
}

/* READ is the menu's first item. It carries BACK, the frequency and one
   primary key and nothing else: the radio, the power, LEARN and the rest of
   the old bar are on SETTINGS, and the other places are the menu's items,
   not tabs along the bottom. */
LS_CASE(subghz_read_has_back_the_frequency_and_one_primary_key)
{
    subghz_home();
    tui_rect pane={1,2,46,63};subghz_settle(pane);
    int x,y;
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(find_text("READ /",&x,&y));
    static const char *const KEY[]={"BACK","FREQUENCY","SETTINGS","START"};
    for(unsigned i=0;i<sizeof(KEY)/sizeof(KEY[0]);i++)
        LS_CHECK_MSG(find_text(KEY[i],&x,&y),"READ has no %s",KEY[i]);
    LS_EQ_INT(ls_scr_subghz_controls(),4);
    /* The old compartments and the old bar are not keys here, and neither
       are the other places. */
    static const char *const GONE[]={"SCAN","LEARN","CATCH","RADIO","OPTIONS","POWER","RECORD","SAVED"};
    for(unsigned i=0;i<sizeof(GONE)/sizeof(GONE[0]);i++)
        LS_CHECK_MSG(!find_text(GONE[i],&x,&y),"%s is still on READ",GONE[i]);
    /* START is the bar along the bottom of a portrait pane, under the list;
       BACK and the frequency share the row above it. */
    int bx,by,sx,sy,fx,fy;
    LS_CHECK(find_text("BACK",&bx,&by));
    LS_CHECK(find_text("FREQUENCY",&fx,&fy));
    LS_CHECK(find_text("START",&sx,&sy));
    LS_EQ_INT(fy,by);
    LS_CHECK(find_text("READ /",&x,&y));
    LS_CHECK_MSG(by<y && sy>y,"BACK row %d, READ's frame row %d, START row %d",by,y,sy);
    /* A tap on BACK is the menu, and a tap on an item there opens its
       page: the analyzer, with the sweep's own key. */
    LS_CHECK(ls_scr_subghz.touch(bx,by));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),0);
    LS_CHECK(find_text("FREQUENCY ANALYZER",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),4);
    LS_CHECK(find_text("ANALYZER /",&x,&y));
    LS_CHECK(find_text("START",&x,&y));
    LS_CHECK(find_text("SWEEP",&x,&y));
    ls_scr_subghz.leave();
}

/* Every page has BACK in the same place and nothing of the old chrome: no
   tabs, no RADIO key, no OPTIONS key. ESC goes back to the menu, O opens
   SETTINGS from wherever it is pressed, and on the menu ESC is not this
   screen's to keep. */
LS_CASE(subghz_every_page_has_back_and_esc_returns_to_the_menu)
{
    subghz_menu();
    tui_rect pane={1,2,46,63};
    int x,y;
    for(char c='1';c<='4';c++) {
        subghz_draw(pane);
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,c));
        subghz_settle(pane);
        LS_CHECK_MSG(ls_scr_subghz_page()==c-'0',"%c opened page %d",c,ls_scr_subghz_page());
        LS_CHECK_MSG(find_text("BACK",&x,&y),"page %c has no BACK",c);
        LS_CHECK_MSG(y<pane.y+5,"page %c: BACK is on row %d",c,y);
        LS_CHECK_MSG(find_text("MENU",&x,&y),"page %c: BACK does not say where to",c);
        LS_CHECK_MSG(!find_text("RADIO",&x,&y),"page %c has a RADIO key",c);
        LS_CHECK_MSG(!find_text("OPTIONS",&x,&y),"page %c has an OPTIONS key",c);
        LS_CHECK_MSG(ls_btn_count_slot(LS_BTN_SLOT_SCREEN)<=(c<='3'?4:3),"page %c: %d keys in its top row",c,
                     ls_btn_count_slot(LS_BTN_SLOT_SCREEN));
        /* SETTINGS, over the page it was asked from. */
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'o'));
        LS_CHECK_MSG(ls_picker_active(),"O on page %c opened nothing",c);
        ls_opt_close();ls_picker_close();
        LS_EQ_INT(ls_scr_subghz_page(),c-'0');
        LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
        subghz_draw(pane);
        LS_CHECK_MSG(ls_scr_subghz_page()==0,"ESC from page %c did not return to the menu",c);
        LS_CHECK(find_text("FREQUENCY ANALYZER",&x,&y));
    }
    /* SETTINGS opens a list. LAST CAPTURE opens the newest card. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'5'));
    LS_CHECK(ls_picker_active());
    ls_opt_close();ls_picker_close();
    LS_EQ_INT(ls_scr_subghz_page(),0);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'6'));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    LS_CHECK(find_text("CAPTURE #",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    LS_CHECK(!ls_scr_subghz.key(LS_TK_ESC,0));
    ls_scr_subghz.leave();
}

/* READ is listening: point it, start it, and act on what it heard. Acting
   is opening a capture - ENTER or one tap, the way OK does on a Flipper -
   onto a page of its own with SEND, SAVE and INFO over its pulses. */
LS_CASE(subghz_read_is_point_run_act)
{
    subghz_home();
    tui_rect pane={1,2,46,63};subghz_settle(pane);
    int x,y;
    LS_CHECK(find_text("FREQUENCY",&x,&y));
    LS_CHECK(find_text("433.920 MHz OOK",&x,&y));
    LS_CHECK(find_text("LISTEN",&x,&y));
    LS_CHECK(find_text("READ / RTL",&x,&y));
    /* SEND belongs to a capture, and is not on the list's page. */
    LS_CHECK(!find_text("SEND",&x,&y));
    /* The one key starts it, and reads STOP while it runs. */
    LS_CHECK(find_text("START",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(rec_watch_enabled());
    subghz_draw(pane);
    LS_CHECK(find_text("LISTENING",&x,&y));
    LS_CHECK(find_text("STOP",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(!rec_watch_enabled());
    /* ENTER on a capture opens it. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    LS_CHECK(!ls_picker_active());
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    LS_CHECK(find_text("CAPTURE #1",&x,&y));
    static const char *const KEY[]={"BACK","SAVE",".SUB","INFO","SEND"};
    for(unsigned i=0;i<sizeof(KEY)/sizeof(KEY[0]);i++)
        LS_CHECK_MSG(find_text(KEY[i],&x,&y),"a capture has no %s",KEY[i]);
    LS_CHECK(find_text("PULSE TRACE",&x,&y));
    LS_EQ_INT(ls_scr_subghz_controls(),4);
    /* BACK is READ again, and one tap on another capture opens that one. */
    LS_CHECK(find_text("BACK",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(!find_text("PULSE TRACE",&x,&y));
    LS_CHECK(find_text("#2",&x,&y));                     /* the capture number, at the right of its row */
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    LS_CHECK(find_text("CAPTURE #2",&x,&y));
    ls_scr_subghz.leave();
}

/* One question, one list. A preset, a typed frequency and a peak the sweep
   found are three answers to "where should it listen": the presets first,
   led by the four a remote is nearly always on, then CUSTOM. Asking while
   it is listening is not refused - the receiver stops, retunes and starts
   again. */
LS_CASE(subghz_tune_offers_presets_typing_and_the_last_sweep)
{
    subghz_home();
    rec_set_freq(433920000);
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'f'));
    LS_CHECK(ls_picker_active());
    fresh();ls_picker_draw(&g_sf,pane);
    int x,y,py,cy;
    LS_CHECK(find_text("TUNE",&x,&y));
    LS_CHECK(find_text("315.0000 MHz",&x,&py));
    LS_CHECK(find_text("433.9200 MHz",&x,&y));
    LS_CHECK(!find_text("TYPE A FREQUENCY",&x,&y));
    LS_CHECK(find_text("CUSTOM...",&x,&cy));
    LS_CHECK_MSG(py<cy,"CUSTOM... on row %d, the first preset on %d",cy,py);
    /* Seventh row: the six presets, then typing. */
    picker_row(6);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_CHECK(ls_numpad_active());
    ls_numpad_close();
    /* A preset tunes, from a tap on the FREQUENCY key as from F. 315 is the
       first row. */
    subghz_draw(pane);
    LS_CHECK(find_text("FREQUENCY",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(ls_picker_active());
    picker_row(0);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_get_freq(),315000000);
    subghz_draw(pane);
    LS_CHECK(find_text("315.000 MHz OOK",&x,&y));
    /* While it listens: stopped, retuned, started again. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'f'));
    LS_CHECK(ls_picker_active());
    picker_row(3);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_get_freq(),915000000);
    LS_CHECK(rec_watch_enabled());
    subghz_draw(pane);
    LS_CHECK(!find_text("before retuning",&x,&y));
    LS_CHECK(find_text("915.000 MHz OOK",&x,&y));
    /* SETTINGS > Frequency shows it. */
    LS_CHECK(subghz_setting("Frequency",pane,&x,&y));
    LS_CHECK(find_text("915",&x,&y));
    ls_opt_close();ls_picker_close();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(!rec_watch_enabled());
    rec_set_freq(433920000);
    ls_scr_subghz.leave();
}

/* A running sweep holds the radio, so starting and stopping it are one
   press each on the analyzer's one key - START sweeps the band it shows,
   with no list to answer first. Where to sweep is the BAND key beside it:
   picking there starts that sweep, and the pick is what START sweeps next. */
LS_CASE(subghz_scan_is_one_press_to_start_and_to_stop)
{
    subghz_home();
    rec_set_freq(433920000);
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    int x,y;
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(!ls_picker_active());
    LS_CHECK(rec_watch_scan_busy());
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),4);
    LS_CHECK(find_text("ANALYZER /",&x,&y));
    LS_CHECK(find_text("433 MHz",&x,&y));
    LS_CHECK(find_text("Sweeping 433.050-434.790 MHz, 32 bins",&x,&y));
    /* The same key, which reads STOP while it runs. */
    LS_CHECK(!find_text("START",&x,&y));
    LS_CHECK(find_text("STOP",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(!ls_picker_active());
    LS_CHECK(!rec_watch_scan_busy());
    subghz_draw(pane);
    LS_CHECK(find_text("START",&x,&y));
    /* BAND asks where, and the answer starts sweeping there. */
    LS_CHECK(find_text("BAND",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(ls_picker_active());
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("SCAN WHERE",&x,&y));
    LS_CHECK(find_text("Watch this frequency",&x,&y));
    picker_row(0);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));       /* watch this frequency */
    LS_CHECK(rec_watch_scan_busy());
    subghz_draw(pane);
    LS_CHECK(find_text("Sweeping 433.770-434.070 MHz, 8 bins",&x,&y));
    /* START remembers it. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(!rec_watch_scan_busy());
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_draw(pane);
    LS_CHECK(find_text("Sweeping 433.770-434.070 MHz, 8 bins",&x,&y));
    /* A band picked mid-sweep needs no STOP first: the running sweep lets
       go and the new one starts. W is BAND's letter on this page. 433 MHz
       again, which is what the cases after this one sweep. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'W'));
    LS_CHECK(ls_picker_active());
    picker_row(2);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    subghz_draw(pane);subghz_draw(pane);
    LS_CHECK(rec_watch_scan_busy());
    LS_CHECK(find_text("Sweeping 433.050-434.790 MHz, 32 bins",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(!rec_watch_scan_busy());
    ls_scr_subghz.leave();
}

/* The chart has the analyzer while it sweeps, with what it found on one line
   under it; the table takes over when the sweep stops. What a sweep found
   stays after it stops, the
   TUNE list offers it, and the next sweep opens on the chart again rather
   than on the last one's findings. */
LS_CASE(subghz_detections_outlive_the_sweep)
{
    subghz_home();
    rec_set_freq(433920000);
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    int x,y;
    LS_CHECK(!find_text("VIEW",&x,&y));
    /* While it sweeps the chart has the whole pane (12-07): what it found is
       the FOUND line under it, the table a tap on LIST away. */
    LS_CHECK(!find_text("DETECTIONS",&x,&y));
    LS_CHECK(find_text("FOUND",&x,&y));
    LS_CHECK(find_text("LIST >",&x,&y));
    LS_CHECK(find_text("floor -120 dBm",&x,&y));
    LS_EQ_INT(ls_scr_subghz_chart_drawn(),0);
    /* Where there is room for one, the chart comes first and the banner's
       counter swaps them. */
    const tui_rect split={1,2,56,24};
    subghz_draw(split);
    LS_CHECK(!find_text("VIEW",&x,&y));
    LS_CHECK(!find_text("DETECTIONS",&x,&y));
    LS_EQ_INT(ls_scr_subghz_chart_drawn(),0);
    LS_CHECK(find_text("DETECTED",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_draw(split);
    LS_CHECK(find_text("DETECTIONS",&x,&y));
    LS_EQ_INT(ls_scr_subghz_chart_drawn(),-1);
    rec_watch_scan_stop();
    subghz_draw(pane);
    LS_CHECK(find_text("DETECTIONS",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'f'));
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("FROM THE LAST SWEEP",&x,&y));
    ls_picker_close();
    /* A new sweep is the chart again, on the pane that shows one of them. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_draw(split);
    LS_CHECK(find_text("ANALYZER / BARS",&x,&y));
    LS_EQ_INT(ls_scr_subghz_chart_drawn(),0);
    LS_CHECK(!find_text("DETECTIONS",&x,&y));
    rec_watch_scan_stop();
    ls_scr_subghz.leave();
}

/* LISTEN HERE: the Flipper's hand-off from the analyser to Read. From a
   detection, mid-sweep, it stops the sweep, tunes READ, starts the receiver
   and goes there; the frequency spins in the banner on the way. From a
   finished sweep it does the same without one to stop, and it retunes a
   WATCH that was already running elsewhere instead of refusing. */
LS_CASE(subghz_analyzer_listen_here_tunes_read_and_starts_listening)
{
    subghz_home();
    rec_set_freq(433920000);
    tui_rect pane={1,2,46,63};int x,y;
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_DOWN,0));      /* the weaker of the two */
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    LS_CHECK(ls_picker_active());
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("DETECTION 434.3550",&x,&y));
    int lx,ly;LS_CHECK(find_text("LISTEN HERE",&lx,&ly));
    int tx,ty;LS_CHECK(find_text("TUNE HERE",&tx,&ty));
    LS_CHECK(ly<ty);                                 /* first */
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_CHECK(!rec_watch_scan_busy());
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(find_text("READ /",&x,&y));
    LS_EQ_INT(rec_get_freq(),434355000);
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(find_text("LISTENING",&x,&y));
    LS_CHECK(find_text("Listening on 434.3550 MHz",&x,&y));
    subghz_settle(pane);
    LS_CHECK(find_text("434.3550 MHz",&x,&y));      /* the dial has landed */
    /* The receiver it started is READ's: back on the analyzer it is off. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    LS_CHECK(!rec_watch_enabled());
    /* From the finished sweep's list, with a WATCH from outside the screen
       running somewhere else. */
    rec_set_freq(433920000);
    LS_CHECK(rec_watch_enable(true));
    subghz_settle(pane);
    LS_CHECK(find_text("DETECTIONS",&x,&y));
    LS_CHECK(find_text("433.4850",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(ls_picker_active());
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    subghz_draw(pane);
    LS_CHECK(find_text("READ /",&x,&y));
    LS_EQ_INT(rec_get_freq(),433485000);
    LS_CHECK(rec_watch_enabled());
    rec_watch_enable(false);rec_set_freq(433920000);
    ls_scr_subghz.leave();
}

/* The finger on the chart. A tap on a column offers that frequency -
   LISTEN HERE again - and never moves the gate; a tap on the gate's track
   puts the gate at that height. */
LS_CASE(subghz_analyzer_chart_tap_offers_listen_here_and_a_track_tap_sets_the_gate)
{
    subghz_home();
    tui_rect pane={1,2,46,63};int x,y;
    rec_watch_scan_set_threshold(25);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    /* The gate's number on its track. */
    LS_CHECK(find_text("25",&x,&y));
    int gx=-1,gy=-1;
    for(int r=0;r<H && gx<0;r++)for(int c=0;c+1<W;c++)
        if(g_back[r*W+c].ch=='2' && g_back[r*W+c+1].ch=='5' &&
           g_back[r*W+c].attr==TUI_ATTR(TUI_BLACK,TUI_RED|TUI_BRIGHT)){gx=c;gy=r;break;}
    LS_CHECK(gx>=0);
    /* A tap on the track six rows above the marker raises the gate, and
       says so; no picker opens. */
    LS_CHECK(ls_scr_subghz.touch(gx+1,gy-6));
    subghz_draw(pane);
    LS_CHECK_MSG(rec_watch_scan_threshold()>26.0f,"a tap on the track left the gate at %.1f",
                 (double)rec_watch_scan_threshold());
    LS_CHECK(find_text("Detect above",&x,&y));
    LS_CHECK(!ls_picker_active());
    rec_watch_scan_set_threshold(25);
    subghz_draw(pane);
    /* A tap on the strong column, left of the track, offers its peak. */
    LS_CHECK(find_text("433.5360 -74",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(pane.x+12,gy-2));
    LS_CHECK(ls_picker_active());
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("PEAK 433.",&x,&y));
    LS_CHECK(find_text("LISTEN HERE",&x,&y));
    ls_picker_close();
    LS_EQ_INT((int)rec_watch_scan_threshold(),25);
    /* ENTER with no detection picked offers the loudest column. */
    rec_watch_sim_hits(0);
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    LS_CHECK(ls_picker_active());
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("PEAK 433.5360",&x,&y));
    ls_picker_close();
    rec_watch_scan_stop();rec_watch_sim_hits(2);
    rec_watch_scan_set_threshold(REC_SCAN_DETECT_DB);
    ls_scr_subghz.leave();
}

/* The gate moves for a finger that went down on its track - anywhere up
   the right edge, a tap at a height or a drag - and says its value while
   it is held. One that went down on the plot is left alone however it
   moves, even onto the track. */
LS_CASE(subghz_analyzer_gate_moves_only_by_a_press_on_its_track)
{
    subghz_home();
    tui_rect pane={1,2,46,63};
    rec_watch_scan_set_threshold(25);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    int gx=-1,gy=-1;
    for(int r=0;r<H && gx<0;r++)for(int c=0;c+1<W;c++)
        if(g_back[r*W+c].ch=='2' && g_back[r*W+c+1].ch=='5' &&
           g_back[r*W+c].attr==TUI_ATTR(TUI_BLACK,TUI_RED|TUI_BRIGHT)){gx=c;gy=r;break;}
    LS_CHECK(gx>=0);
    int x,y;
    /* Down on the track three rows under the line, dragged up past it: the
       track is the control, so the gate follows. */
    rec_watch_sim_finger(true,gx,gy+3,gx,gy-8);
    subghz_draw(pane);subghz_draw(pane);
    LS_CHECK_MSG(rec_watch_scan_threshold()>26.0f,"a press on the track did not take the gate: %.1f",
                 (double)rec_watch_scan_threshold());
    rec_watch_sim_finger(false,0,0,0,0);subghz_draw(pane);
    rec_watch_scan_set_threshold(25);subghz_draw(pane);
    /* Down on the chart, far left, dragged onto the track. */
    rec_watch_sim_finger(true,pane.x+6,gy,gx,gy-8);
    subghz_draw(pane);
    LS_EQ_INT((int)rec_watch_scan_threshold(),25);
    rec_watch_sim_finger(false,0,0,0,0);subghz_draw(pane);
    /* Down on the line itself: it follows the finger up, and says so. */
    rec_watch_sim_finger(true,gx+1,gy+1,gx+1,gy-8);
    subghz_draw(pane);
    const float dragged=rec_watch_scan_threshold();
    LS_CHECK_MSG(dragged>26.0f,"the gate did not follow the line: %.1f",(double)dragged);
    subghz_draw(pane);
    char call[24];snprintf(call,sizeof(call),"DETECT %.0f dB",(double)dragged);
    LS_CHECK_MSG(find_text(call,&x,&y),"no %s beside the line",call);
    /* Let go: it stays where it was put, and the line says where. */
    rec_watch_sim_finger(false,0,0,0,0);
    subghz_draw(pane);
    LS_CHECK(rec_watch_scan_threshold()==dragged);
    LS_CHECK(!find_text(call,&x,&y));
    LS_CHECK(find_text("Detect above",&x,&y));
    rec_watch_scan_stop();
    rec_watch_scan_set_threshold(REC_SCAN_DETECT_DB);
    ls_scr_subghz.leave();
}

/* A transmitter in the same room stands far over the floor. The top of the
   track is always above the tallest column, so one press there puts the
   cut-off over it. */
void rec_watch_sim_strong(float dbm);
LS_CASE(subghz_analyzer_track_reaches_above_a_strong_column)
{
    subghz_home();
    tui_rect pane={1,2,46,63};
    rec_watch_scan_set_threshold(25);
    rec_watch_sim_strong(-45.0f);                 /* 75 dB over a -120 floor */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    int gx=-1,gy=-1;
    for(int r=0;r<H && gx<0;r++)for(int c=0;c+1<W;c++)
        if(g_back[r*W+c].ch=='2' && g_back[r*W+c+1].ch=='5' &&
           g_back[r*W+c].attr==TUI_ATTR(TUI_BLACK,TUI_RED|TUI_BRIGHT)){gx=c;gy=r;break;}
    LS_CHECK(gx>=0);
    /* Up the track from the marker to its top row. */
    int top=gy;
    while(top>0 && g_back[(top-1)*W+gx+1].ch==LS_TUI_BLOCK_FULL)top--;
    LS_CHECK(top<gy);
    rec_watch_sim_finger(true,gx+1,top,gx+1,top);
    subghz_draw(pane);
    rec_watch_sim_finger(false,0,0,0,0);
    subghz_draw(pane);
    LS_CHECK_MSG(rec_watch_scan_threshold()>75.0f,"the top of the track sets only %.1f dB",
                 (double)rec_watch_scan_threshold());
    rec_watch_sim_strong(-74.0f);
    rec_watch_scan_stop();
    rec_watch_scan_set_threshold(REC_SCAN_DETECT_DB);
    ls_scr_subghz.leave();
}

/* The WATERFALL chart, U on the analyzer: the chart becomes a pixel
   waterfall - image cells, not a grid of coloured blocks - and the DETECT
   track beside it is still the solid control a tap sets. Back on BARS no
   image cell is left. */
LS_CASE(subghz_analyzer_waterfall_is_pixels_beside_a_live_track)
{
    s_fake_images = true;
    s_fake_image_src = NULL;
    subghz_home();
    tui_rect pane={1,2,46,63};
    rec_watch_scan_set_threshold(25);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'u'));
    for(int i=0;i<12;i++){ls_shim_time_advance(500000);subghz_draw(pane);}
    int image=0;
    for(int i=0;i<W*H;i++)if((uint8_t)g_back[i].ch==(uint8_t)LS_TUI_IMAGE_CELL)image++;
    LS_CHECK_MSG(image>200,"only %d image cells in the waterfall",image);
    int gx=-1,gy=-1;
    for(int r=0;r<H && gx<0;r++)for(int c=0;c+1<W;c++)
        if(g_back[r*W+c].ch=='2' && g_back[r*W+c+1].ch=='5' &&
           g_back[r*W+c].attr==TUI_ATTR(TUI_BLACK,TUI_RED|TUI_BRIGHT)){gx=c;gy=r;break;}
    LS_CHECK(gx>=0);
    int top=gy;
    while(top>0 && g_back[(top-1)*W+gx+1].ch==LS_TUI_BLOCK_FULL)top--;
    LS_CHECK(top<gy);
    rec_watch_sim_finger(true,gx+1,top,gx+1,top);
    subghz_draw(pane);
    rec_watch_sim_finger(false,0,0,0,0);
    subghz_draw(pane);
    LS_CHECK_MSG(rec_watch_scan_threshold()>25.0f,"a tap at the top of the track left %.1f dB",
                 (double)rec_watch_scan_threshold());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'u'));
    subghz_draw(pane);
    image=0;
    for(int i=0;i<W*H;i++)if((uint8_t)g_back[i].ch==(uint8_t)LS_TUI_IMAGE_CELL)image++;
    LS_EQ_INT(image,0);
    /* BARS gave the panel's picture back. */
    LS_CHECK(s_fake_image_src == NULL);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'u'));
    subghz_draw(pane);
    LS_CHECK(s_fake_image_src != NULL);
    rec_watch_scan_stop();
    rec_watch_scan_set_threshold(REC_SCAN_DETECT_DB);
    ls_scr_subghz.leave();
    /* So did leaving, with the fall still chosen. */
    LS_CHECK(s_fake_image_src == NULL);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'u'));   /* the stored style back to BARS */
    ls_scr_subghz.leave();
    s_fake_images = false;
}

/* ON DETECTION LISTEN is LISTEN HERE done by the first hit. The analyzer
   says it is armed while it sweeps, and when the runtime hands off, READ
   follows. */
LS_CASE(subghz_on_detection_listen_is_armed_on_the_analyzer_and_hands_off_to_read)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    rec_watch_scan_stop();
    ls_scr_subghz.enter();
    tui_rect pane={1,2,46,63};int x,y;
    rec_watch_scan_on_hit(REC_SCAN_ON_HIT_CATCH);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    LS_CHECK(find_text("ARMED: 1ST HIT > READ",&x,&y));
    rec_watch_sim_catch(433536000);
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(find_text("READ /",&x,&y));
    LS_CHECK(rec_watch_enabled());
    LS_EQ_INT(rec_get_freq(),433536000);
    LS_CHECK(find_text("Caught 433.5360 MHz",&x,&y));
    /* Stopped by hand, the same mode does not hand anything off. */
    rec_watch_enable(false);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));    /* STOP */
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),4);
    LS_CHECK(find_text("ANALYZER /",&x,&y));
    LS_CHECK(!rec_watch_enabled());
    /* Not armed: the chip says what a hit does instead. */
    rec_watch_scan_on_hit(REC_SCAN_ON_HIT_BUZZ);
    subghz_draw(pane);
    LS_CHECK(find_text("ON HIT: BUZZ",&x,&y));
    rec_set_freq(433920000);
    ls_scr_subghz.leave();rec_watch_select_source(REC_SOURCE_RTL);
}

/* CATCH is the analyzer's other way of finding something. X shows its
   slice and its bursts in the analyzer's body under CATCH's own keys and
   its own settings list, and BACK brings the sweep back without leaving
   the page. */
LS_CASE(subghz_catch_lives_on_the_analyzer)
{
    subghz_home();
    tui_rect pane={1,2,46,63};int x,y;
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'x'));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),4);
    LS_CHECK(find_text("STOPPED 433.920000",&x,&y));
    LS_CHECK(find_text("Waiting for real bursts",&x,&y));
    LS_CHECK(find_text("WATCH",&x,&y) && find_text("ALL",&x,&y));
    LS_CHECK(find_text("RAW",&x,&y));
    LS_CHECK(find_text("CATCH",&x,&y));
    /* BACK says where it goes: to the sweep, not the menu. */
    LS_CHECK(find_text("BACK",&x,&y));
    LS_CHECK(find_text("SWEEP",&x,&y));
    LS_CHECK(!find_text("MENU",&x,&y));
    LS_CHECK_MSG(ls_scr_subghz_controls()<=4,"%d controls beside BACK in CATCH",ls_scr_subghz_controls());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'o'));
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("CATCH OPTIONS",&x,&y));
    ls_opt_close();ls_picker_close();
    /* BACK leaves CATCH for the sweep's view, still on the analyzer. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),4);
    LS_CHECK(!find_text("Waiting for real bursts",&x,&y));
    LS_CHECK(find_text("ANALYZER /",&x,&y));
    LS_CHECK(find_text("MENU",&x,&y));
    /* START sweeps from there. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    subghz_settle(pane);
    LS_CHECK(!find_text("Waiting for real bursts",&x,&y));
    /* And the sweep's SETTINGS lead to CATCH's under its name, last. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'o'));
    ls_picker_select(ls_scr_subghz_option_row("Catch setup"));
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("CATCH bursts",&x,&y));
    LS_CHECK(find_text("Catch setup",&x,&y));
    ls_opt_close();ls_picker_close();
    rec_watch_scan_stop();
    ls_scr_subghz.leave();
}

/* SETTINGS holds every setting with its value, and it is the same list
   wherever it is opened from: the menu's fifth item, or O on any page. */
LS_CASE(subghz_settings_lists_every_row_from_every_page)
{
    tui_rect pane={1,2,46,63};
    int x,y;
    /* The menu's SETTINGS card: every row. Each page's own SETTINGS key: that
       page's rows, under its name, and not another page's. */
    static const struct { char from; const char *title,*has,*hasnt; } FROM[]={
        {'5',"SUB-GHZ OPTIONS",NULL,NULL},
        {'1',"READ OPTIONS","Modulation","Detect threshold"},
        {'2',"RECORD RAW OPTIONS","TX power","LEARN a remote"},
        {'3',"SEND OPTIONS","TX limits","Analyzer chart"},
        {'4',"ANALYZER OPTIONS","Analyzer chart","Modulation"}};
    for(unsigned f=0;f<sizeof(FROM)/sizeof(FROM[0]);f++) {
        subghz_menu();
        rec_set_freq(433920000);
        subghz_draw(pane);
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,FROM[f].from));
        subghz_draw(pane);
        if(FROM[f].from!='5') {
            LS_CHECK_MSG(find_text("SETTINGS",&x,&y),"page %c has no SETTINGS key",FROM[f].from);
            LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'o'));
        }
        LS_CHECK(ls_picker_active());
        fresh();ls_picker_draw(&g_sf,pane);
        LS_CHECK_MSG(find_text(FROM[f].title,&x,&y),"page %c: no %s",FROM[f].from,FROM[f].title);
        if(FROM[f].from=='5') {
            /* The list scrolls; put the cursor on each row in turn. */
            for(int i=0;i<SG_SETTINGS;i++)
                LS_CHECK_MSG(subghz_setting(SG_SETTING[i],pane,&x,&y),"SETTINGS has no %s row",SG_SETTING[i]);
            LS_CHECK(subghz_setting("Frequency",pane,&x,&y));
            LS_CHECK(find_text("433.9200 MHz",&x,&y));
            LS_CHECK(subghz_setting("Analyzer chart",pane,&x,&y));
            LS_CHECK(find_text("BARS",&x,&y));
            /* The names the chart rows had are gone with the old list. */
            LS_CHECK(!find_text("Spectrum",&x,&y));
        } else {
            LS_CHECK_MSG(subghz_setting(FROM[f].has,pane,&x,&y),"page %c lists no %s",FROM[f].from,FROM[f].has);
            LS_CHECK_MSG(ls_scr_subghz_option_row(FROM[f].hasnt)<0,"page %c lists %s",FROM[f].from,FROM[f].hasnt);
        }
        ls_opt_close();ls_picker_close();
        ls_scr_subghz.leave();
    }
}

/* RECORD RAW is a page with one key: a press arms REC's slicer, the banner
   says it is armed and how loud the band is against the trigger, and the
   burst it keeps lands in SAVED. D asks for it from anywhere and goes
   there; from READ that leaves READ, so READ's receiver stops and is not
   brought back. The full level view is still there, from the banner's chip
   or V, and comes back to RECORD RAW. A WATCH that was running from outside
   the screen is paused for the recording and given back after it. On a
   receiver that cannot record, D says why. */
LS_CASE(subghz_record_raw_arms_on_its_page_and_lands_in_saved)
{
    const rec_hub_status_t saved_hub = s_rec;
    subghz_home();
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    int x,y;
    const int before=ls_tui_screen_current();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));LS_CHECK(rec_watch_enabled());
    s_rec.phase=REC_ARMED;s_rec.captures=3;s_rec.mag_now=200;s_rec.mag_thresh=600;
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    LS_EQ_INT(ls_tui_screen_current(),before);
    LS_EQ_INT(ls_scr_subghz_page(),2);
    LS_CHECK(!rec_watch_enabled());               /* READ was left */
    LS_CHECK(ls_scr_subghz_holds_radio());
    subghz_draw(pane);
    LS_CHECK(find_text("RECORD RAW /",&x,&y));
    LS_CHECK(find_text("RECORDING",&x,&y));
    LS_CHECK(find_text("Press the remote",&x,&y));
    LS_CHECK(find_text("STOP",&x,&y));
    LS_CHECK(find_text("ARMED",&x,&y));
    /* Something else that wants the receiver says how to let RECORD go. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'f'));
    LS_CHECK(!ls_picker_active());
    subghz_draw(pane);
    LS_CHECK(find_text("Stop RECORD first",&x,&y));
    LS_CHECK(!find_text("(D)",&x,&y));            /* the key only with a keyboard */
    ls_shim_keypad(1);
    subghz_draw(pane);
    LS_CHECK(find_text("Stop RECORD first (D)",&x,&y));
    ls_shim_keypad(-1);
    /* The chip opens REC's full view, which BACK leaves for RECORD RAW,
       still armed. */
    LS_CHECK(find_text("RECORDING",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),7);
    LS_CHECK(find_text("CAPTURE",&x,&y));
    LS_CHECK(find_text("LEVEL",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),2);
    LS_CHECK(find_text("RECORD RAW /",&x,&y));
    LS_CHECK(ls_scr_subghz_holds_radio());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'v'));
    subghz_draw(pane);
    LS_CHECK(find_text("LEVEL",&x,&y));
    LS_CHECK(find_text("BACK",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_EQ_INT(ls_scr_subghz_page(),2);
    /* The burst lands: the banner lets go, the line says where it went. */
    s_rec.phase=REC_CAPTURING;s_rec.edges=47;
    subghz_draw(pane);
    LS_CHECK(find_text("Capturing  47 edges",&x,&y));
    s_rec.phase=REC_DONE;s_rec.captures=4;
    subghz_draw(pane);
    LS_CHECK(!find_text("RECORDING",&x,&y));
    LS_CHECK(find_text("Recorded 47 edges",&x,&y));
    LS_CHECK(find_text("in SAVED",&x,&y));
    LS_CHECK(find_text("RECORD",&x,&y));          /* the key is RECORD again */
    LS_CHECK(!ls_scr_subghz_holds_radio());
    /* READ's receiver was stopped by leaving READ, not paused for this:
       nothing brings it back. */
    ls_shim_time_advance(800000);subghz_draw(pane);
    LS_CHECK(!rec_watch_enabled());
    /* The menu marks SAVED until it has been opened. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(pane);
    LS_CHECK(find_text("NEW",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(pane);
    LS_CHECK(!find_text("NEW",&x,&y));
    /* A WATCH from outside the screen, running when RECORD is pressed, is
       let go of the slicer for the recording and comes back once the card
       write is done, not while it runs. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_draw(pane);
    LS_CHECK(rec_watch_enable(true));
    s_rec.phase=REC_ARMED;
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    LS_CHECK(!rec_watch_enabled());
    subghz_draw(pane);
    LS_CHECK(find_text("RECORDING",&x,&y));
    LS_CHECK(find_text("WATCH off for the recording",&x,&y));
    s_rec.phase=REC_DONE;s_rec.captures=5;
    subghz_draw(pane);
    LS_CHECK(find_text("Recorded 47 edges",&x,&y));
    LS_CHECK(!rec_watch_enabled());               /* the card write is REC's */
    s_rec_save_busy=true;
    ls_shim_time_advance(800000);subghz_draw(pane);
    LS_CHECK(!rec_watch_enabled());
    s_rec_save_busy=false;
    subghz_draw(pane);
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(find_text("Recorded 47 edges",&x,&y));
    /* D again records again, and stops on a second D - and that WATCH,
       which was on, is on again. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(pane);
    LS_CHECK(!rec_watch_enabled());
    LS_CHECK(find_text("RECORDING",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(pane);
    LS_CHECK(!find_text("RECORDING",&x,&y));
    LS_CHECK(find_text("RECORD stopped; WATCH on",&x,&y));
    LS_CHECK(rec_watch_enabled());
    /* With autosave off the capture is only in memory: WATCH stays off so
       it is not re-armed over before a SAVE. */
    s_rec_autosave_on=false;
    s_rec.phase=REC_ARMED;
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(pane);
    s_rec.phase=REC_DONE;s_rec.captures=6;
    subghz_draw(pane);
    ls_shim_time_advance(800000);subghz_draw(pane);
    LS_CHECK(find_text("Recorded 47 edges",&x,&y));
    LS_CHECK(!rec_watch_enabled());
    s_rec_autosave_on=true;
    /* The SX1262 has neither REC's slicer nor I/Q to keep: D says so and
       stays where it was, and RECORD RAW says the same in its body. */
    ls_scr_subghz.leave();
    rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_draw(pane);
    LS_CHECK(!find_text("RECORD",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(find_text("RECORD needs the",&x,&y));
    LS_CHECK(!ls_scr_subghz_holds_radio());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(pane);
    LS_CHECK(find_text("RECORD needs the",&x,&y));
    LS_CHECK(find_text("SETTINGS > Radio",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    LS_CHECK(!ls_scr_subghz_holds_radio());
    rec_watch_select_source(REC_SOURCE_RTL);
    s_rec = saved_hub;
    ls_scr_subghz.leave();
}

/* The LR2021 both demodulates FSK and keeps raw I/Q, so it has LEARN and
   RECORD RAW together: LEARN live in SETTINGS, RECORD RAW's key live on its
   page, and neither page cut or spilled in portrait or landscape. RECORD
   there is the I/Q recorder. */
LS_CASE(subghz_lr2021_learns_from_settings_and_records_iq_on_record_raw)
{
    ls_exp_fake_lora_chip(LS_LORA_CHIP_LR20XX);
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    const tui_rect panes[]={{1,2,46,63},{1,2,113,24}};
    int x,y;
    static const char *const READ_KEY[]={"BACK","FREQUENCY","START"};
    static const char *const RAW_KEY[]={"BACK","FREQUENCY","RECORD","NEXT BURST"};
    for(unsigned p=0;p<2;p++) {
        LS_CHECK(read_page(&ls_scr_subghz));
        subghz_settle(panes[p]);
        for(unsigned i=0;i<sizeof(READ_KEY)/sizeof(READ_KEY[0]);i++)
            LS_CHECK_MSG(find_text(READ_KEY[i],&x,&y),"%dx%d READ has no %s",panes[p].w,panes[p].h,READ_KEY[i]);
        LS_EQ_INT(escaped(panes[p]),0);
        /* READ's SETTINGS has LEARN, live on this radio. */
        LS_CHECK(subghz_setting("LEARN a remote",panes[p],&x,&y));
        ls_opt_close();ls_picker_close();
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
        subghz_settle(panes[p]);
        for(unsigned i=0;i<sizeof(RAW_KEY)/sizeof(RAW_KEY[0]);i++)
            LS_CHECK_MSG(find_text(RAW_KEY[i],&x,&y),"%dx%d RECORD RAW has no %s",panes[p].w,panes[p].h,RAW_KEY[i]);
        LS_CHECK(!find_text("RECORD needs the",&x,&y));
        LS_EQ_INT(escaped(panes[p]),0);
        /* RECORD RAW's SETTINGS has the recorder view, live on this radio. */
        LS_CHECK(subghz_setting("Recorder view",panes[p],&x,&y));
        ls_opt_close();ls_picker_close();
    }
    /* LEARN from its row, on READ's SETTINGS. */
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_settle(panes[0]);
    rec_watch_sim_learn_pending(true);
    LS_CHECK(subghz_setting("LEARN a remote",panes[0],&x,&y));
    LS_CHECK(ls_picker_touch(x,y));
    LS_CHECK(rec_watch_learn_busy());
    LS_EQ_INT(ls_scr_subghz_page(),1);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'l'));
    LS_CHECK(!rec_watch_learn_busy());
    rec_watch_sim_learn_pending(false);
    subghz_draw(panes[0]);
    /* RECORD from its page. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(panes[0]);
    LS_EQ_INT(ls_scr_subghz_page(),2);
    LS_CHECK(find_text("RECORDING",&x,&y));
    LS_CHECK(find_text("I/Q",&x,&y));
    rec_watch_sim_iq_done("Saved /sdcard/subghz/LR_433920.sub");
    subghz_draw(panes[0]);
    LS_CHECK(!find_text("RECORDING",&x,&y));
    LS_CHECK(find_text("Saved /sdcard/subghz",&x,&y));
    ls_scr_subghz.leave();
    rec_watch_select_source(REC_SOURCE_RTL);
    ls_exp_fake_lora_chip(LS_LORA_CHIP_SX126X);
}

/* SAVED holds what was caught; ENTER or one tap on a capture opens the page
   READ opens for it - SEND, SAVE, INFO - and BACK from there is SAVED. */
LS_CASE(subghz_saved_opens_what_was_caught)
{
    subghz_home();
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    subghz_settle(pane);
    int x,y;
    LS_CHECK(find_text("CAUGHT",&x,&y));
    LS_CHECK(find_text("#1",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    LS_CHECK(!ls_picker_active());
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    LS_CHECK(find_text("CAPTURE #1",&x,&y));
    LS_CHECK(find_text("SEND",&x,&y));
    LS_CHECK(find_text("INFO",&x,&y));
    /* BACK names SAVED, and goes there. */
    LS_CHECK(find_text("BACK",&x,&y));
    LS_CHECK(find_text("SAVED",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),3);
    LS_CHECK(find_text("CAUGHT",&x,&y));
    /* One tap opens the one under the finger. */
    LS_CHECK(find_text("#2",&x,&y));                     /* the capture number, at the right of its row */
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    LS_CHECK(find_text("CAPTURE #2",&x,&y));
    ls_scr_subghz.leave();
}

#include "subghz_file.h"
int rec_watch_sim_replay_dbm(void);
/* SEND is one press, at the power written on its face. T sends the picked
   capture from READ; on the capture's page SEND is the primary key, + and -
   step the power it shows, and ENTER is SEND. */
LS_CASE(subghz_send_is_one_press_at_the_power_on_its_face)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(read_page(&ls_scr_subghz));
    /* From BENCH, whatever power an earlier case left. */
    for(int i=0;i<SUBGHZ_TX_STEPS;i++){ls_scr_subghz.key(LS_TK_CHAR,'-');subghz_draw(pane);}
    subghz_draw(pane);
    int x,y;
    LS_CHECK(find_text("-9 dBm",&x,&y));
    LS_CHECK(find_text("BENCH",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'t'));
    LS_CHECK(!ls_picker_active());
    LS_EQ_INT(rec_watch_sim_replay_dbm(),-9);
    subghz_draw(pane);
    LS_EQ_INT(ls_scr_subghz_page(),1);
    /* The capture's page: the power is the value on SEND. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    int sx,sy;
    LS_CHECK(find_text_last("SEND",&sx,&sy));
    LS_CHECK(find_text_last("-9 dBm",&x,&y));
    LS_CHECK_MSG(y==sy+1,"SEND on row %d, its power on row %d",sy,y);
    const int top=subghz_tx_step_dbm(SUBGHZ_TX_STEPS-1,false);
    char face[16];snprintf(face,sizeof(face),"%+d dBm",top);
    for(int i=0;i<SUBGHZ_TX_STEPS-1;i++){LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'+'));subghz_draw(pane);}
    LS_CHECK(find_text(subghz_tx_step_name(SUBGHZ_TX_STEPS-1),&x,&y));
    LS_CHECK(find_text_last(face,&x,&y));
    LS_EQ_INT(y,sy+1);
    LS_CHECK(ls_scr_subghz.touch(sx,sy));
    LS_EQ_INT(rec_watch_sim_replay_dbm(),top);
    subghz_draw(pane);
    /* + past the top comes round to BENCH, and ENTER sends at it. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'+'));
    subghz_draw(pane);
    LS_CHECK(find_text("BENCH",&x,&y));
    LS_CHECK(find_text_last("-9 dBm",&x,&y));
    LS_EQ_INT(y,sy+1);
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_watch_sim_replay_dbm(),-9);
    subghz_draw(pane);
    /* - stops at the bottom. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'+'));
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'-'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'-'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'t'));
    LS_EQ_INT(rec_watch_sim_replay_dbm(),-9);
    subghz_draw(pane);
    rec_watch_select_source(REC_SOURCE_RTL);
    ls_scr_subghz.leave();
}

LS_CASE(subghz_send_pauses_watch_and_resumes_it)
{
    subghz_home();
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
    LS_CHECK(rec_watch_enabled());
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'t'));
    LS_CHECK(!rec_watch_enabled());
    int x,y;
    subghz_draw(pane);
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
    LS_CHECK(!rec_watch_enabled());
    ls_scr_subghz.leave();
    (void)x;(void)y;
}

/* A capture's page sends now, with SEND; MORE holds the rest - SEND AT,
   which asks for a power first, PIN and JOURNAL - and not a second copy of
   the two keys beside it. */
void rec_watch_sim_air(const rec_air_t *v);
/* READ holds a decoded frame through the old timeout and leaves the list
   available on dismissal. The lssim replay checks exercise TX completion. */
LS_CASE(subghz_air_option_keeps_read_until_dismissed)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'5'));
    LS_CHECK(ls_picker_active());
    picker_find("Send view");
    LS_CHECK(ls_picker_key(LS_TK_RIGHT,0));
    LS_CHECK(settings_get_subghz_expert()&(1<<12));
    LS_CHECK(ls_picker_key(LS_TK_ESC,0));

    static rec_air_t v;
    v.kind=REC_AIR_PACKET;v.freq_hz=433794342;v.baud=2400;v.dev_hz=20000;
    v.pre_bits=32;v.sync_bits=32;v.sync=0xD391D391u;
    const uint8_t body[]={0x04,0x04,0x00,0x01,0xD0,0x71};
    memcpy(v.bytes,body,sizeof(body));v.nbytes=sizeof(body);v.crc=true;v.length_byte=true;
    v.dur_us=(32u+32u+8u*sizeof(body))*1000000u/2400u;
    rec_watch_sim_air(&v);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'1'));
    ls_shim_time_advance(15000000);
    subghz_draw(pane);
    int x,y;
    LS_CHECK(find_text("RX 433.7943 MHz",&x,&y));
    LS_CHECK(find_text("2400 bd",&x,&y));
    LS_CHECK(find_text("D391D391",&x,&y));
    LS_CHECK(find_text("D071 OK",&x,&y));
    LS_CHECK(find_text("DISMISS",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_draw(pane);
    LS_CHECK(!find_text("ON THE AIR",&x,&y));
    LS_CHECK(find_text("READ /",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'5'));
    picker_find("Send view");
    LS_CHECK(ls_picker_key(LS_TK_LEFT,0));
    LS_CHECK(!(settings_get_subghz_expert()&(1<<12)));
    LS_CHECK(ls_picker_key(LS_TK_ESC,0));
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_draw(pane);
    LS_CHECK(!find_text("ON THE AIR",&x,&y));
    LS_EQ_INT(escaped(pane),0);
    ls_scr_subghz.leave();
}

LS_CASE(subghz_capture_page_sends_now_and_info_opens_power)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_scr_subghz.enter();
    tui_rect pane={1,2,46,63};subghz_draw(pane);
    LS_CHECK(read_page(&ls_scr_subghz));
    for(int i=0;i<SUBGHZ_TX_STEPS;i++){ls_scr_subghz.key(LS_TK_CHAR,'-');subghz_draw(pane);}
    LS_CHECK(ls_scr_subghz.key(LS_TK_DOWN,0));
    LS_CHECK(ls_scr_subghz.key(LS_TK_DOWN,0));
    subghz_draw(pane);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'c'));
    LS_CHECK(!ls_picker_active());
    subghz_settle(pane);
    LS_EQ_INT(ls_scr_subghz_page(),5);
    int x,y;
    LS_CHECK(find_text("CAPTURE #3",&x,&y));
    /* SEND, now, at the power on it. */
    LS_CHECK(find_text_last("SEND",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(!ls_picker_active());
    LS_EQ_INT(rec_watch_sim_replay_dbm(),-9);
    subghz_draw(pane);
    /* INFO puts the measured facts and actions on their own page. */
    LS_CHECK(find_text("INFO",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(!ls_picker_active());
    subghz_draw(pane);
    LS_CHECK(find_text("CAPTURE INFO",&x,&y));
    LS_CHECK(find_text("POWER",&x,&y));
    LS_CHECK(find_text("PIN",&x,&y));
    LS_CHECK(find_text("JOURNAL",&x,&y));
    LS_CHECK(!find_text("SEND NOW",&x,&y));
    LS_CHECK(!find_text("SAVE .SUB",&x,&y));
    LS_CHECK(find_text("POWER",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(ls_picker_active());
    fresh();ls_picker_draw(&g_sf,pane);
    LS_CHECK(find_text("SEND AT",&x,&y));
    LS_CHECK(find_text("-9 dBm",&x,&y));
    LS_CHECK(find_text("10 dBm",&x,&y));
    LS_CHECK(LS_TX_UNLOCKED || !find_text("22 dBm",&x,&y));
    const int top=subghz_tx_step_dbm(SUBGHZ_TX_STEPS-1,false);
    for(int i=0;i<SUBGHZ_TX_STEPS-1;i++)LS_CHECK(ls_picker_key(LS_TK_DOWN,0));
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_watch_sim_replay_dbm(),top);
    /* The power picked there is the power on SEND from then on. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(pane);
    char face[16];snprintf(face,sizeof(face),"%+d dBm",top);
    int sx,sy;
    LS_CHECK(find_text_last("SEND",&sx,&sy));
    LS_CHECK(find_text(face,&x,&y));
    LS_EQ_INT(y,sy+1);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'-'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'+'));
    subghz_draw(pane);
    LS_CHECK(find_text(subghz_tx_step_name(SUBGHZ_TX_STEPS-1),&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'t'));
    LS_EQ_INT(rec_watch_sim_replay_dbm(),top);
    subghz_draw(pane);
    for(int i=0;i<SUBGHZ_TX_STEPS-1;i++)LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'-'));
    rec_watch_select_source(REC_SOURCE_RTL);
    ls_scr_subghz.leave();
}

/* ROWS SPENT ON CONTROLS VERSUS ROWS SPENT ON THE SIGNAL.

   A landscape pane has a third of the rows a portrait one does. With the
   keyboard attached its keys do the page's work, so none are drawn and the
   rows go to the captures. Without it the keys take the compact form, one
   row of frames above the list and no bar along the bottom. */
LS_CASE(subghz_landscape_spends_its_rows_on_the_signal)
{
    subghz_home();
    const tui_rect pane={1,2,113,24};
    ls_shim_keypad(1);
    subghz_settle(pane);
    const int body=find_row_text("READ / RTL");
    LS_CHECK_MSG(body>=0 && body-pane.y<=3,"landscape READ: captures start on row %d",body);
    LS_EQ_INT(find_row_text("BACK"),-1);
    LS_EQ_INT(find_row_text("START"),-1);
    LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_WATERFALL),0);
    LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_SCREEN),0);
    LS_CHECK_MSG((pane.y+pane.h-body)*2>pane.h,"only %d of %d rows left for the captures",
                 pane.y+pane.h-body,pane.h);
    /* Without a keyboard on the full landscape pane the keys may take one
       more row, label over value. */
    ls_shim_keypad(0);
    const tui_rect full={1,2,113,28};
    subghz_draw(full);
    LS_CHECK(find_row_text("FREQUENCY")>=0 && find_row_text("START")>=0);
    LS_CHECK(find_row_text("READ / RTL")-find_row_text("FREQUENCY")<=5);
    LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_SCREEN),5);
    LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_WATERFALL),0);
    ls_shim_keypad(-1);
    ls_scr_subghz.leave();
}

/* A split can add a second row of keys, but each caption stays above
   its complete value on both widths. */
LS_CASE(subghz_keeps_the_frequency_and_mode_on_equal_keys)
{
    subghz_home();
    rec_set_freq(433920000);
    const tui_rect panes[]={{1,2,94,24},{1,2,56,24}};
    for (int i=0;i<2;i++) {
        int x=0,y=0,vy=0;
        subghz_settle(panes[i]);
        LS_CHECK(find_text("FREQUENCY",&x,&y));
        LS_CHECK(find_text("433.920 MHz OOK",&x,&vy));   /* whole */
        LS_CHECK_MSG(vy==y+1,"FREQUENCY on row %d, its value on row %d",y,vy);
        LS_CHECK(!find_text("FREQUENCY 433",&x,&y));
        LS_CHECK(find_text("START",&x,&y));
        LS_CHECK(find_text("LISTEN",&x,&vy));
        LS_EQ_INT(vy,y+1);
        LS_CHECK(!find_text("START LIS",&x,&y));
        LS_CHECK(find_text("BACK",&x,&y));
        LS_CHECK(find_text("MENU",&x,&vy));
        LS_EQ_INT(vy,y+1);
        LS_EQ_INT(escaped(panes[i]),0);
    }
    ls_scr_subghz.leave();
}

/* Portrait has the rows to spare, and the fatter target is worth them: the
   top row is label over value in a tall frame, and the primary key is a bar
   the width of the pane along the bottom, where a thumb is. */
LS_CASE(subghz_portrait_puts_one_fat_primary_key_along_the_bottom)
{
    subghz_home();
    const tui_rect pane={1,2,46,63};
    subghz_settle(pane);
    const int bar=find_row_text("FREQUENCY");
    const int body=find_row_text("READ / RTL");
    LS_CHECK_MSG(bar>=0 && body>bar,"portrait READ: bar=%d body=%d",bar,body);
    int x,y;
    LS_CHECK(!find_text("START LISTEN",&x,&y));
    LS_CHECK(!find_text("BACK MENU",&x,&y));
    LS_CHECK_MSG(body-bar>=4,"portrait bar collapsed to %d rows",body-bar);
    /* START is the one key in the bottom bar, under everything else. */
    LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_WATERFALL),1);
    LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_SCREEN),4);
    LS_CHECK(find_text("START",&x,&y));
    LS_CHECK_MSG(y>body && y>=pane.y+pane.h-7,"START is on row %d of a pane ending at %d",y,pane.y+pane.h);
    LS_EQ_INT(ls_btn_hit_slot(x,y,LS_BTN_SLOT_WATERFALL),0);
    LS_EQ_INT(ls_btn_hit_slot(pane.x+3,y,LS_BTN_SLOT_WATERFALL),0);
    LS_EQ_INT(ls_btn_hit_slot(pane.x+pane.w-4,y,LS_BTN_SLOT_WATERFALL),0);
    LS_CHECK(ls_scr_subghz.touch(pane.x+3,y));
    LS_CHECK(rec_watch_enabled());
    ls_scr_subghz.leave();
    LS_CHECK(!rec_watch_enabled());
}

/* THE LAYOUT, HELD TO ITS RULES.

   The screen that shipped before this one passed every case above it: they
   asked whether each key did its job, and none asked how many keys there
   were, whether the first thing on the screen was something to press, or
   whether opening a page took the radio. A wall of eight keys and a
   waterfall that started by itself under a key reading BARS were both
   correct by every check there was. These are the checks there were not:
   the app opens on a menu, no page has more than four controls beside BACK,
   the analyzer takes nothing until START, the chart named is the chart
   drawn, and a page left lets go of what it started. */
static const tui_rect SG_PORTRAIT={0,6,52,64},SG_LANDSCAPE={0,2,118,27};
static int subghz_image_cells(void)
{
    int n=0;
    for(int i=0;i<W*H;i++)if((uint8_t)g_back[i].ch==(uint8_t)LS_TUI_IMAGE_CELL)n++;
    return n;
}
/* Every key on the page, counted off the hit tables the taps are answered
   from: both bars, less BACK. */
static int subghz_keys_drawn(void)
{
    return ls_btn_count_slot(LS_BTN_SLOT_SCREEN)+ls_btn_count_slot(LS_BTN_SLOT_WATERFALL)-1;
}

LS_CASE(subghz_opens_on_a_menu_of_large_items)
{
    static const char *const ITEM[]={"READ","RECORD RAW","SAVED","FREQUENCY ANALYZER","SETTINGS","LAST CAPTURE"};
    static const tui_rect PANE[]={{0,6,52,64},{0,2,118,27}};
    for(unsigned p=0;p<2;p++) {
        subghz_menu();
        subghz_draw(PANE[p]);
        int x,y;
        LS_EQ_INT(ls_scr_subghz_page(),0);
        for(unsigned i=0;i<sizeof(ITEM)/sizeof(ITEM[0]);i++)
            LS_CHECK_MSG(find_text(ITEM[i],&x,&y),"pane %u: no %s on the menu",p,ITEM[i]);
        /* A menu, not a console: nothing to operate, no key bar at all. */
        static const char *const GONE[]={"WATCH","POWER","LEARN","OPTIONS","PATTERN","BACK","START"};
        for(unsigned i=0;i<sizeof(GONE)/sizeof(GONE[0]);i++)
            LS_CHECK_MSG(!find_text(GONE[i],&x,&y),"pane %u: %s is on the menu",p,GONE[i]);
        LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_SCREEN),0);
        LS_EQ_INT(ls_scr_subghz_controls(),0);
        /* Opening the app has not started anything. */
        LS_CHECK(!rec_watch_enabled() && !rec_watch_scan_busy() && !ls_scr_subghz_holds_radio());
        LS_EQ_INT(subghz_image_cells(),0);
        /* Each item is a large target: its name sits in the card's top
           edge, as on SET, and a tap well inside the card, below it, opens
           it; BACK returns to the menu. */
        for(int i=0;i<4;i++) {
            subghz_draw(PANE[p]);
            LS_CHECK(find_text(ITEM[i],&x,&y));
            LS_CHECK(ls_scr_subghz.touch(x+1,p?y+2:y+3));
            subghz_draw(PANE[p]);
            LS_CHECK_MSG(ls_scr_subghz_page()==i+1,"pane %u: %s opened page %d",p,ITEM[i],ls_scr_subghz_page());
            LS_CHECK(find_text("BACK",&x,&y));
            LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
            LS_EQ_INT(ls_scr_subghz_page(),0);
        }
        /* SETTINGS is the expert list, over the menu. */
        subghz_draw(PANE[p]);
        LS_CHECK(find_text("SETTINGS",&x,&y));
        LS_CHECK(ls_scr_subghz.touch(x+1,y));
        LS_CHECK(ls_picker_active());
        ls_picker_close();
        LS_EQ_INT(ls_scr_subghz_page(),0);
        /* On the menu, ESC is not this screen's: it leaves the app. */
        LS_CHECK(!ls_scr_subghz.key(LS_TK_ESC,0));
        ls_scr_subghz.leave();
    }
}

/* "Add a horizontal waveform like the Flipper does": READ while listening
   draws what the receiver hears as a braille trace over the list, and a
   burst lights it green and says SIGNAL; stopped, the trace goes and the
   list has the room back. */
static int braille_cells(tui_rect pane,uint8_t *green)
{
    int n=0;*green=0;
    for(int y=pane.y;y<pane.y+pane.h;y++)
        for(int x=pane.x;x<pane.x+pane.w;x++) {
            const tui_cell c=g_sf.back[y*g_sf.w+x];
            if(c.ch>=0x2800 && c.ch<=0x28ff){n++;if((c.attr&0x0f)==(TUI_GREEN|TUI_BRIGHT))(*green)++;}
        }
    return n;
}
LS_CASE(subghz_read_draws_a_live_braille_trace_while_listening)
{
    static const tui_rect PANE[]={{0,6,52,64},{0,2,118,27}};
    if(esp_timer_get_time()<=0)ls_shim_time_set(10000000);
    for(unsigned p=0;p<2;p++) {
        subghz_menu();
        subghz_draw(PANE[p]);
        LS_CHECK(read_page(&ls_scr_subghz));
        LS_EQ_INT(ls_scr_subghz_page(),1);
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
        LS_CHECK(rec_watch_enabled());
        /* A quiet second, then a remote. */
        rec_scope_reset();
        for(int i=0;i<200;i++)rec_scope_level(-86.0f,REC_SCOPE_BUCKET_US);
        for(int i=0;i<30;i++)rec_scope_level(-38.0f,REC_SCOPE_BUCKET_US);
        subghz_draw(PANE[p]);
        uint8_t green;int x,y;
        LS_CHECK_MSG(braille_cells(PANE[p],&green)>=20,"pane %u: no trace while listening",p);
        LS_CHECK_MSG(green>0,"pane %u: the burst is not lit",p);
        LS_CHECK(find_text("SIGNAL",&x,&y));
        /* The list is still there under it. */
        LS_CHECK(find_text("this boot",&x,&y));
        /* Stopped: only the captures' own bursts stand there, and a carrier now changes nothing. */
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
        LS_CHECK(!rec_watch_enabled());
        subghz_draw(PANE[p]);
        const int still=braille_cells(PANE[p],&green);
        for(int i=0;i<30;i++)rec_scope_level(-38.0f,REC_SCOPE_BUCKET_US);
        subghz_draw(PANE[p]);
        LS_EQ_INT(braille_cells(PANE[p],&green),still);
        LS_CHECK(!find_text("SIGNAL",&x,&y));
        ls_scr_subghz.leave();
    }
}

LS_CASE(subghz_no_page_has_more_than_four_controls_beside_back)
{
    static const tui_rect PANE[]={{0,6,52,64},{0,2,118,27},{1,2,46,63}};
    /* Each page as it opens, and again with its job running. */
    static const struct { const char *name,*keys,*must; } PAGE[]={
        {"READ","1","STOP"},{"READ stopped","1w","START"},
        {"RECORD RAW","2","RECORD"},{"RECORD RAW armed","2d","STOP"},
        {"SAVED","3","SAVED"},
        {"ANALYZER","4","START"},{"ANALYZER sweeping","4n","STOP"},
        {"CAPTURE","1\n","SEND"},{"CAPTURE from SAVED","3\n","SEND"},
        {"RECORDER VIEW","2v","BACK"},
    };
    for(unsigned p=0;p<sizeof(PANE)/sizeof(PANE[0]);p++)
    for(unsigned i=0;i<sizeof(PAGE)/sizeof(PAGE[0]);i++) {
        subghz_menu();
        subghz_draw(PANE[p]);
        for(const char *k=PAGE[i].keys;*k;k++) {
            if(*k=='\n')LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
            else LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,*k));
            subghz_draw(PANE[p]);
        }
        subghz_settle(PANE[p]);
        int x,y;
        LS_CHECK_MSG(ls_scr_subghz_page()!=0,"%s: still on the menu",PAGE[i].name);
        LS_CHECK_MSG(find_text("BACK",&x,&y),"%s pane %u: no BACK",PAGE[i].name,p);
        LS_CHECK_MSG(find_text(PAGE[i].must,&x,&y),"%s pane %u: no %s",PAGE[i].name,p,PAGE[i].must);
        LS_CHECK_MSG(ls_scr_subghz_controls()<=4,"%s pane %u: %d controls",PAGE[i].name,p,ls_scr_subghz_controls());
        LS_CHECK_MSG(subghz_keys_drawn()<=4,"%s pane %u: %d keys drawn beside BACK",PAGE[i].name,p,subghz_keys_drawn());
        /* The count the screen reports is the count on the glass. */
        if(strcmp(PAGE[i].name,"RECORDER VIEW"))
            LS_CHECK_MSG(subghz_keys_drawn()==ls_scr_subghz_controls(),"%s pane %u: reports %d, drew %d",
                         PAGE[i].name,p,ls_scr_subghz_controls(),subghz_keys_drawn());
        /* And the old wall is not behind any of them. As words: the banner
           counts what the sweep DETECTED and the analyzer lists DETECTIONS,
           and neither is the DETECT key. */
        static const char *const GONE[]={"OPTIONS","PATTERN","DETECT","POWER"};
        for(unsigned g=0;g<sizeof(GONE)/sizeof(GONE[0]);g++)
            LS_CHECK_MSG(!find_word(GONE[g]),"%s pane %u: %s key is back",PAGE[i].name,p,GONE[g]);
        ls_scr_subghz.leave();
        rec_disarm();
    }
}

LS_CASE(subghz_analyzer_takes_no_radio_until_start)
{
    s_fake_images=true;s_fake_image_src=NULL;
    for(int chip=0;chip<2;chip++) {
        /* The second pass is the LR2021 alone, where the page used to open
           on its live I/Q. */
        if(chip) {
            ls_rsel_hw_t hw;memset(&hw,0,sizeof(hw));
            hw.present[LS_RSEL_LORA]=true;hw.lora_lr20xx=true;
            hw.lora_caps=LS_LORA_CAP_LORA|LS_LORA_CAP_FSK;hw.lora_name="LR2021";
            lssim_rsel_board(&hw);
            ls_exp_fake_lora_chip(LS_LORA_CHIP_LR20XX);
        }
        subghz_menu();
        subghz_draw(SG_PORTRAIT);
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
        for(int i=0;i<20;i++){ls_shim_time_advance(100000);subghz_draw(SG_PORTRAIT);}
        int x,y;
        LS_CHECK(find_text("ANALYZER /",&x,&y));
        LS_CHECK(find_text("START",&x,&y));
        LS_CHECK_MSG(!rec_watch_scan_busy(),"chip %d: a sweep started on entry",chip);
        LS_CHECK_MSG(!rec_watch_enabled(),"chip %d: the receiver started on entry",chip);
        LS_CHECK_MSG(!ls_scr_subghz_holds_radio(),"chip %d: the page holds the radio before START",chip);
        LS_CHECK_MSG(ls_scr_subghz_chart_drawn()==-1,"chip %d: a chart (%d) was drawn before START",chip,ls_scr_subghz_chart_drawn());
        LS_CHECK_MSG(subghz_image_cells()==0,"chip %d: %d waterfall cells before START",chip,subghz_image_cells());
        LS_CHECK(s_fake_image_src==NULL);
        /* START is what starts it, by its key and by a tap on it. */
        LS_CHECK(find_text("START",&x,&y));
        LS_CHECK(ls_scr_subghz.touch(x,y));
        subghz_draw(SG_PORTRAIT);
        LS_CHECK_MSG(rec_watch_scan_busy(),"chip %d: START did not start the sweep",chip);
        LS_CHECK(ls_scr_subghz_holds_radio());
        LS_CHECK(find_text("STOP",&x,&y));
        LS_CHECK(ls_scr_subghz.touch(x,y));
        subghz_draw(SG_PORTRAIT);
        LS_CHECK(!rec_watch_scan_busy());
        ls_scr_subghz.leave();
        LS_CHECK(!ls_scr_subghz_holds_radio());
    }
    ls_exp_fake_lora_chip(LS_LORA_CHIP_SX126X);
    board_usual();
    s_fake_images=false;
}

LS_CASE(subghz_chart_label_is_the_chart_drawn)
{
    s_fake_images=true;s_fake_image_src=NULL;
    subghz_menu();
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    int x,y;char title[40];
    /* BARS, WATERFALL, and BARS again: each time the frame names the chart,
       the screen reports having drawn that one, and the glass agrees - a
       waterfall is image cells, bars are none. */
    for(int pass=0;pass<3;pass++) {
        for(int i=0;i<12;i++){ls_shim_time_advance(500000);subghz_draw(SG_PORTRAIT);}
        const char *label=ls_scr_subghz_chart_label();
        const bool falls=pass==1;
        LS_CHECK_MSG(!strcmp(label,falls?"WATERFALL":"BARS"),"pass %d: the chart is called %s",pass,label);
        snprintf(title,sizeof(title),"ANALYZER / %s",label);
        LS_CHECK_MSG(find_text(title,&x,&y),"pass %d: the frame does not say %s",pass,title);
        LS_CHECK_MSG(ls_scr_subghz_chart_drawn()==(falls?2:0),"pass %d: labelled %s, drew chart %d",
                     pass,label,ls_scr_subghz_chart_drawn());
        if(falls)LS_CHECK_MSG(subghz_image_cells()>200,"WATERFALL drew %d image cells",subghz_image_cells());
        else LS_CHECK_MSG(subghz_image_cells()==0,"BARS drew %d waterfall cells",subghz_image_cells());
        LS_CHECK(!find_text(falls?"/ BARS":"/ WATERFALL",&x,&y));
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'u'));
    }
    /* Third press put it on WATERFALL; back to BARS for the cases after. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'u'));
    rec_watch_scan_stop();
    ls_scr_subghz.leave();
    LS_CHECK(s_fake_image_src==NULL);
    s_fake_images=false;
}

LS_CASE(subghz_leaving_a_page_stops_what_it_started)
{
    /* READ: START listens, BACK stops. */
    subghz_menu();
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(read_page(&ls_scr_subghz));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(rec_watch_enabled());
    /* A capture opened from READ is still READ: it goes on listening. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_ENTER,0));
    subghz_draw(SG_PORTRAIT);
    int x,y;
    LS_CHECK(find_text("CAPTURE #",&x,&y));
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("READ /",&x,&y));
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(find_text("BACK",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_draw(SG_PORTRAIT);
    LS_EQ_INT(ls_scr_subghz_page(),0);
    LS_CHECK_MSG(!rec_watch_enabled(),"BACK from READ left the receiver on");
    LS_CHECK(!ls_scr_subghz_holds_radio());
    /* Another page's key from READ stops READ's receiver too. */
    LS_CHECK(read_page(&ls_scr_subghz));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
    LS_CHECK(rec_watch_enabled());
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK_MSG(!rec_watch_enabled(),"going to SAVED left the receiver on");
    /* The analyzer: START sweeps, BACK stops. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(rec_watch_scan_busy());
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK_MSG(!rec_watch_scan_busy(),"BACK from the analyzer left the sweep running");
    LS_CHECK(!ls_scr_subghz_holds_radio());
    /* RECORD RAW: RECORD arms, BACK disarms. */
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(ls_scr_subghz_holds_radio());
    LS_CHECK(rec_active());
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK_MSG(!ls_scr_subghz_holds_radio(),"BACK from RECORD RAW left it armed");
    LS_CHECK(!rec_active());
    /* Leaving the app is leaving every page. */
    LS_CHECK(read_page(&ls_scr_subghz));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'w'));
    LS_CHECK(rec_watch_enabled());
    ls_scr_subghz.leave();
    LS_CHECK_MSG(!rec_watch_enabled(),"leaving the app left the receiver on");
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'4'));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'n'));
    LS_CHECK(rec_watch_scan_busy());
    ls_scr_subghz.leave();
    LS_CHECK_MSG(!rec_watch_scan_busy(),"leaving the app left the sweep running");
    LS_CHECK(!ls_scr_subghz_holds_radio());
    /* What it did not start is not its to stop: a WATCH from the console
       outlives a walk through the pages. */
    subghz_menu();
    LS_CHECK(rec_watch_enable(true));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'1'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));
    ls_scr_subghz.leave();
    LS_CHECK(rec_watch_enabled());
    rec_watch_enable(false);
}

/* A file on the card opens to SEND, RENAME and DELETE, as a saved signal
   does on a Flipper. */
LS_CASE(subghz_saved_file_opens_to_send_rename_delete)
{
    char dir[96];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_saved");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    char path[160],to[160];
    snprintf(path,sizeof(path),"%s/garage.sub",dir);
    FILE *f=fopen(path,"w");
    LS_CHECK(f!=NULL);
    fputs("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
          "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
          "RAW_Data: 300 -300 300 -900 900 -300 300 -300 300 -900 900 -300 300 -9000\n",f);
    fclose(f);
    s_rec_dir=dir;
    subghz_menu();
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    subghz_draw(SG_PORTRAIT);
    int x,y;
    LS_CHECK(find_text("garage",&x,&y));
    /* A tap opens it. */
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("SEND",&x,&y));
    LS_CHECK(find_text("RENAME",&x,&y));
    LS_CHECK(find_text("INFO",&x,&y));
    LS_CHECK(find_text("BACK",&x,&y));
    LS_CHECK(!find_text("PLAY ONCE",&x,&y));          /* the player's own bar is not under them */
    LS_CHECK_MSG(subghz_keys_drawn()==4,"%d keys beside BACK on a file",subghz_keys_drawn());
    /* RENAME types a new name; the file moves and stays open. */
    LS_CHECK(find_text("RENAME",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(ls_keyboard_active());
    for(int i=0;i<12;i++)ls_keyboard_key(LS_TK_BACKSPACE,0);
    for(const char *c="gate";*c;c++)ls_keyboard_key(LS_TK_CHAR,*c);
    ls_keyboard_key(LS_TK_ENTER,0);
    LS_CHECK(!ls_keyboard_active());
    struct stat st;
    snprintf(to,sizeof(to),"%s/gate.sub",dir);
    if(stat(to,&st)!=0)snprintf(to,sizeof(to),"%s/GATE.sub",dir);
    LS_CHECK_MSG(stat(to,&st)==0,"the renamed file is not on the card");
    LS_CHECK(stat(path,&st)!=0);
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("INFO",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("DELETE",&x,&y));
    /* DELETE asks first, and KEEP IT is where the cursor starts. */
    LS_CHECK(ls_scr_subghz.touch(x,y));
    LS_CHECK(ls_picker_active());
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_CHECK(stat(to,&st)==0);
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("DELETE",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(x,y));
    picker_find("DELETE");
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_CHECK_MSG(stat(to,&st)!=0,"DELETE left the file on the card");
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("Deleted",&x,&y));
    LS_CHECK(!find_text("RENAME",&x,&y));              /* back on SAVED */
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    unlink(to);unlink(path);rmdir(dir);
}

/* "Recording 915 doesn't show on the list": RECORD RAW said "Recorded ...
   in SAVED" and its own list stayed as it was until the page was left and
   opened again. The card is read again once REC's worker has the file
   written, while the page is still open. */
LS_CASE(subghz_record_raw_lists_the_recording_without_leaving_the_page)
{
    const rec_hub_status_t saved_hub=s_rec;
    char dir[96],path[200];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_landed");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    s_rec_dir=dir;
    subghz_menu();
    s_rec.phase=REC_ARMED;s_rec.captures=3;s_rec.freq_hz=915000000u;
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    int x,y;
    LS_CHECK(!find_text("FILES ON THE CARD",&x,&y) && !find_text("LS_915000",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'d'));
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("RECORDING",&x,&y));
    /* The burst ends; REC's worker is still writing the file. */
    s_rec.phase=REC_DONE;s_rec.captures=4;
    s_rec_save_busy=true;
    subghz_draw(SG_PORTRAIT);
    LS_CHECK(find_text("Recorded 47 edges",&x,&y));
    snprintf(path,sizeof(path),"%s/LS_915000_2026-12-02T14-03-22Z.sub",dir);
    FILE *f=fopen(path,"w");
    LS_CHECK(f!=NULL);
    fputs("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 915000000\n"
          "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
          "RAW_Data: 300 -300 300 -900 900 -300 300 -300 300 -900 900 -300 300 -9000\n",f);
    fclose(f);
    subghz_draw(SG_PORTRAIT);
    s_rec_save_busy=false;
    ls_shim_time_advance(600000);
    subghz_settle(SG_PORTRAIT);
    LS_EQ_INT(ls_scr_subghz_page(),2);                 /* never left RECORD RAW */
    LS_CHECK_MSG(find_text("FILES ON THE CARD",&x,&y),"the list was not read again");
    LS_CHECK(find_text("LS_915000",&x,&y));
    ls_scr_subghz.leave();
    s_rec=saved_hub;
    s_rec_dir="/sdcard/rec";
    unlink(path);rmdir(dir);
}

/* "The naming here is so annoying to read, it's all garbage and I can't tell
   what's what": a file row says its frequency and kind first, then when it
   was written and how big it is - the file name is the second line. LS-1247. */
/* when: seconds since 1970 UTC, or 0 to leave the file dated now. The board's
   zone on the bench is UTC, so the row's date reads the same hour. */
static bool sg_write_sub(const char *path,const char *text,time_t when)
{
    FILE *f=fopen(path,"w");
    if(!f)return false;
    fputs(text,f);fclose(f);
    if(!when)return true;
    struct utimbuf t={when,when};
    return utime(path,&t)==0;
}
/* The same for what READ caught: a row was "[RX] #12 433.9200MHz x3" over a
   code. It says the frequency and what was heard, how often, on which radio
   and when, and the capture's number goes to the right. LS-1247. */
void rec_watch_sim_event_heard(int i,bool this_boot,uint64_t ms);
LS_CASE(subghz_caught_rows_say_frequency_what_and_when)
{
    const int64_t ten_min=600000000;
    if(esp_timer_get_time()<ten_min)ls_shim_time_advance(ten_min-esp_timer_get_time());
    const uint64_t now_ms=(uint64_t)esp_timer_get_time()/1000;
    subghz_home();
    rec_watch_sim_event_heard(0,true,now_ms-4*60000);
    rec_watch_sim_event_heard(1,false,now_ms+3600000);  /* a later "ms" from a boot that ran longer */
    rec_watch_sim_event_heard(2,true,now_ms);
    subghz_settle(SG_PORTRAIT);
    int x,y;
    LS_CHECK_MSG(find_text("433.920 MHz  OOK24 A53C19",&x,&y),"a decoded capture does not say its frequency and code");
    LS_CHECK(find_text("433.920 MHz  repeating OOK burst",&x,&y));
    LS_CHECK(find_text("433.920 MHz  repeating FSK burst",&x,&y));
    LS_CHECK(find_text("heard 20x",&x,&y));
    LS_CHECK(find_text("4 min ago",&x,&y));
    LS_CHECK(find_text("this boot, just now",&x,&y));
    LS_CHECK_MSG(find_text("earlier boot",&x,&y),"a capture from before a restart does not say so");
    LS_CHECK(!find_text("[RX]",&x,&y) && !find_text("[SD]",&x,&y));
    LS_CHECK(!find_text("MHz x",&x,&y));
    ls_scr_subghz.leave();
    subghz_menu();
    rec_watch_sim_event_heard(0,true,now_ms-4*60000);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("4 min ago",&x,&y));
    LS_CHECK(find_text("433.920 MHz  OOK24 A53C19",&x,&y));
    LS_CHECK(!find_text("edges  ",&x,&y));
    ls_scr_subghz.leave();
    for(int i=0;i<3;i++)rec_watch_sim_event_heard(i,true,0);
}

/* On the LR board, recordings made before the board's zone was set carry a
   card date in UTC, and the row read 7:34p for one made at 2:34p Eastern. A
   LakeShark name holds the exact UTC time it was made ("..._2026-11-24T19-
   34-04Z"); the row takes its date from there, and the card's only for a
   name without one. */
/* Newest first by when a recording was made - its name's time where it has
   one, as its row's date is. One made before the zone was set carries a
   card date hours late and sorted above one made after it, and SEND on
   RECORD RAW sends the top one. */
LS_CASE(subghz_files_sort_by_the_time_their_row_shows)
{
    char dir[96],stamped[200],garage[200];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_order");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    snprintf(stamped,sizeof(stamped),"%s/LS_433920_2026-11-24T19-34-04Z.sub",dir);
    snprintf(garage,sizeof(garage),"%s/garage.sub",dir);
    static const char sub[]="Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                            "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
                            "RAW_Data: 300 -300 300 -900 900 -300 300 -9000\n";
    LS_CHECK(sg_write_sub(stamped,sub,1795566844));   /* made 19:34, the card says 00:34 the next day */
    LS_CHECK(sg_write_sub(garage,sub,1795557600));    /* 2026-11-24 22:00 */
    s_rec_dir=dir;
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    int x,yg,ys;
    LS_CHECK(find_text("garage.sub",&x,&yg));
    LS_CHECK(find_text("LS_433920_2026-11-24T19-34-04Z.sub",&x,&ys));
    LS_CHECK_MSG(yg<ys,"the 19:34 recording is listed above the 22:00 one (rows %d and %d)",ys,yg);
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    unlink(stamped);unlink(garage);rmdir(dir);
}

#ifdef _WIN32
/* A header the card would not give up once (the file held open elsewhere,
   too many files open) is read again next time, not remembered as "no
   frequency" until the file changes. */
LS_CASE(subghz_file_header_that_failed_to_read_is_read_again)
{
    char dir[96],path[200];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_retry");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    snprintf(path,sizeof(path),"%s/garage.sub",dir);
    LS_CHECK(sg_write_sub(path,"Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                               "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
                               "RAW_Data: 300 -300 300 -900 900 -300 300 -9000\n",1795557600));
    const int held=_sopen(path,_O_RDONLY,_SH_DENYRW);
    LS_CHECK(held>=0);
    s_rec_dir=dir;
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    int x,y;
    LS_CHECK(find_text("garage.sub",&x,&y));
    LS_CHECK(!find_text("433.920 MHz  OOK  garage",&x,&y));   /* could not be read */
    _close(held);
    ls_scr_subghz.leave();
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    LS_CHECK_MSG(find_text("433.920 MHz  OOK  garage",&x,&y),"a header that failed once is never read again");
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    unlink(path);rmdir(dir);
}
#endif

LS_CASE(subghz_file_row_date_comes_from_the_name_stamp)
{
    char dir[96],path[200];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_stamp");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    snprintf(path,sizeof(path),"%s/lriq_433794_2026-11-24T19-34-04Z.sub",dir);
    LS_CHECK(sg_write_sub(path,"Filetype: LakeShark SubGhz IQ File\nVersion: 1\nFrequency: 433794342\n"
                               "Protocol: LR2021_IQ\nSampleRate: 125000\nSamples: 2\nIQ_Data: 0000000000000000\n",
                          1795566844));   /* the card says 2026-11-25 00:34:04, five hours off */
    LS_CHECK(ls_tz_is_utc() && !ls_tz_24h());
    s_rec_dir=dir;
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    int x,y;
    LS_CHECK(find_text("433.794 MHz  I/Q",&x,&y));
    LS_CHECK(!find_text("LR2021 I/Q",&x,&y));
    LS_CHECK_MSG(find_text("Nov 24 7:34p",&x,&y),"the row took the card's date over the name's");
    LS_CHECK(!find_text("Nov 25",&x,&y));
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    unlink(path);rmdir(dir);
}

/* The list walked down with the cursor until a text is on the page. */
static bool sg_until(const char *text,int *x,int *y)
{
    for(int i=0;i<60;i++) {
        if(find_text(text,x,y))return true;
        ls_scr_subghz.key(LS_TK_DOWN,0);
        subghz_draw(SG_PORTRAIT);
    }
    return false;
}

LS_CASE(subghz_file_rows_say_frequency_type_date_and_size)
{
    char dir[96],iq[200],garage[200],broken[200],longname[200];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_rows");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    snprintf(iq,sizeof(iq),"%s/lriq_2026-11-10T22-33-09Z.sub",dir);
    snprintf(garage,sizeof(garage),"%s/garage.sub",dir);
    snprintf(broken,sizeof(broken),"%s/broken.sub",dir);
    snprintf(longname,sizeof(longname),"%s/a_remote_with_a_very_long_name_given_by_hand.sub",dir);
    LS_CHECK(sg_write_sub(iq,"Filetype: LakeShark SubGhz IQ File\nVersion: 1\nFrequency: 915000000\n"
                             "Protocol: LR2021_IQ\nSampleRate: 125000\nSamples: 2\nIQ_Data: 0000000000000000\n",0));
    LS_CHECK(sg_write_sub(garage,"Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                                 "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
                                 "RAW_Data: 300 -300 300 -900 900 -300 300 -9000\n",1795529400));   /* 2026-11-24 14:10 */
    LS_CHECK(sg_write_sub(broken,"Filetype: Flipper SubGhz RAW File\n",315532800));   /* 1980-01-01: FAT with no clock */
    LS_CHECK(sg_write_sub(longname,"Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                                   "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
                                   "RAW_Data: 300 -300 300 -900 900 -300 300 -9000\n",1795165500));   /* 2026-11-20 09:05 */
    LS_CHECK(ls_tz_is_utc() && !ls_tz_24h());
    s_rec_dir=dir;
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    int x,y;
    LS_CHECK_MSG(find_text("915.000 MHz  I/Q",&x,&y),"the I/Q recording does not say its frequency and kind");
    LS_CHECK(!find_text("LR2021 I/Q",&x,&y));
    LS_CHECK(find_text("433.920 MHz  OOK  garage",&x,&y));
    LS_CHECK(find_text("Nov 24 2:10p",&x,&y));
    LS_CHECK(find_text("garage.sub",&x,&y));            /* the file name, on the second line */
    LS_CHECK(find_text("broken",&x,&y));
    LS_CHECK_MSG(!find_text("0.000 MHz  ",&x,&y),"a file with no Frequency line shows 0.000 MHz");
    LS_CHECK_MSG(!find_text("Jan  1",&x,&y) && !find_text("Jan 1 ",&x,&y),"a file written with the clock unset shows a date");
    LS_CHECK(!find_text("bytes",&x,&y));
    /* A long name given by hand is cut short of the date, never over it. */
    LS_CHECK_MSG(find_text("Nov 20 9:05a",&x,&y),"the long name overwrote its date");
    ls_scr_subghz.leave();
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("TILES",&x,&y));                 /* a tile has the facts and the day */
    LS_CHECK(sg_until("garage",&x,&y));
    LS_CHECK(find_text_below("garage","433.920 MHz",&x,&y));
    LS_CHECK(find_text("Nov 24",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'v'));        /* a row has the time too */
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("ROWS",&x,&y));
    LS_CHECK(sg_until("915.000 MHz",&x,&y));
    LS_CHECK(!find_text("LR2021 I/Q",&x,&y));
    LS_CHECK(find_text("garage",&x,&y));
    LS_CHECK(find_text_below("garage","[ OOK ]",&x,&y));
    LS_CHECK(find_text_below("garage","433.920 MHz",&x,&y));
    LS_CHECK(find_text("Nov 24 2:10p",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'v'));
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    unlink(iq);unlink(garage);unlink(broken);unlink(longname);rmdir(dir);
}

/* ---- the library: a card of its own, sg_card_screens (bench/CMakeLists.txt) */
#define SGC "sg_card_screens"
#define SG_RAW "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: %lu\n" \
               "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: %d -300 300 -900 900 -300 300 -9000\n"
#define SG_KEY "Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n" \
               "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: %s\nBit: %d\nKey: %s\n%s"
static void sg_wipe(const char *dir)
{
    DIR *d=opendir(dir);
    if(!d)return;
    char p[600];
    for(struct dirent *e;(e=readdir(d))!=NULL;) {
        if(!strcmp(e->d_name,".") || !strcmp(e->d_name,".."))continue;
        struct stat st;
        snprintf(p,sizeof(p),"%s/%.200s",dir,e->d_name);
        if(!stat(p,&st) && S_ISDIR(st.st_mode))sg_wipe(p);
        else unlink(p);
    }
    closedir(d);
    ls_test_rmdir(dir);
}
/* A file and the folders it is in. */
static void sg_put(const char *path,const char *text)
{
    char p[300];
    snprintf(p,sizeof(p),"%s",path);
    for(char *c=strchr(p,'/');c;c=strchr(c+1,'/')){*c=0;ls_test_mkdir(p);*c='/';}
    LS_CHECK_MSG(sg_write_sub(path,text,1795529400),"%s",path);
}
static bool sg_there(const char *path){struct stat st;return !stat(path,&st);}
static void sg_tap(const char *text)
{
    int x,y;
    LS_CHECK_MSG(sg_until(text,&x,&y),"no \"%s\" on the page",text);
    LS_CHECK_MSG(ls_scr_subghz.touch(x,y),"\"%s\" takes no tap",text);
    subghz_settle(SG_PORTRAIT);
}
static void sg_type(const char *text)
{
    LS_CHECK(ls_keyboard_active());
    for(int i=0;i<40;i++)ls_keyboard_key(LS_TK_BACKSPACE,0);
    for(;*text;text++)ls_keyboard_key(LS_TK_CHAR,*text);
    ls_keyboard_key(LS_TK_ENTER,0);
    subghz_settle(SG_PORTRAIT);
}
static void sg_library(void)
{
    char t[500];
    int seed=300;
    ls_scr_subghz.leave();
    sg_wipe(SGC);
    static const char *const RAW[]={"Garage doors/Front/left.sub","Garage doors/Front/right.sub","Garage doors/spare.sub","Ceiling fan/high.sub"};
    for(size_t i=0;i<sizeof(RAW)/sizeof(RAW[0]);i++) {
        char p[200];
        snprintf(p,sizeof(p),SGC "/subghz/%s",RAW[i]);
        snprintf(t,sizeof(t),SG_RAW,i==3?315000000ul:433920000ul,seed++);
        sg_put(p,t);
    }
    snprintf(t,sizeof(t),SG_KEY,"Princeton",24,"00 00 00 00 00 95 D5 D4","TE: 400\n");
    sg_put(SGC "/subghz/Ceiling fan/light.sub",t);
    snprintf(t,sizeof(t),SG_KEY,"KeeLoq",64,"C2 8F A9 B1 35 CC 12 34","");
    sg_put(SGC "/subghz/Ceiling fan/roller.sub",t);
    s_rec_dir=SGC "/none";
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'3'));
    subghz_settle(SG_PORTRAIT);
}
static void sg_library_end(void)
{
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    sg_wipe(SGC);
}

LS_CASE(subghz_library_opens_folders_by_tile_row_and_path)
{
    sg_library();
    int x,y;
    LS_CHECK(find_text("SAVED / 6 SIGNALS",&x,&y));
    LS_CHECK(find_text("FAVOURITES",&x,&y) && find_text("RECENTLY SENT",&x,&y) && find_text("IMPORT",&x,&y));
    LS_CHECK(sg_until("Garage doors",&x,&y));
    LS_CHECK(find_text("3 signals",&x,&y));             /* what its folders hold counts */
    sg_tap("Garage doors");
    LS_CHECK(find_text("spare",&x,&y) && find_text("2 signals",&x,&y));
    sg_tap("Front");
    LS_CHECK(find_text("left",&x,&y) && find_text("right",&x,&y) && !find_text("spare",&x,&y));
    /* One level up by its name on the path, all the way by SAVED. */
    sg_tap("Garage doors");
    LS_CHECK(find_text("spare",&x,&y));
    sg_tap("Front");
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));                     /* BACK is one level as well */
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("spare",&x,&y));
    sg_tap("TILES");
    LS_CHECK(find_text("ROWS",&x,&y) && find_text("[ OOK ]",&x,&y) && find_text("Front",&x,&y));
    sg_tap("ROWS");
    LS_CHECK(find_text("TILES",&x,&y));
    sg_library_end();
}

LS_CASE(subghz_library_searches_sorts_and_filters)
{
    sg_library();
    int x,y;
    sg_tap("SEARCH");
    sg_type("fan");
    LS_CHECK(find_text("3 FOUND",&x,&y));               /* the folder's name finds what is in it */
    LS_CHECK(find_text("Ceiling fan",&x,&y));
    LS_CHECK(!find_text("spare",&x,&y));
    sg_tap("SEARCH");
    sg_type("315");
    LS_CHECK(find_text("1 FOUND",&x,&y) && find_text("high",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));                     /* out of the search, still on SAVED */
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("SAVED / 6 SIGNALS",&x,&y));
    sg_tap("Ceiling fan");
    sg_tap("ORDER");
    LS_CHECK(ls_picker_active());
    picker_find("NAME");
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    subghz_settle(SG_PORTRAIT);
    int hx,hy,rx,ry;
    LS_CHECK(find_text("high",&hx,&hy) && find_text("roller",&rx,&ry) && hy<ry);
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'s'));
    picker_find("NEWEST");
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    sg_library_end();
}

LS_CASE(subghz_key_files_open_with_their_facts_and_rolling_code_stays_put)
{
    sg_library();
    int x,y;
    sg_tap("Ceiling fan");
    LS_CHECK(find_text("Princeton 24 bit",&x,&y) && find_text("ROLLING CODE",&x,&y));
    sg_tap("light");
    LS_CHECK(find_text("Princeton",&x,&y) && find_text("95 D5 D4",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));
    subghz_settle(SG_PORTRAIT);
    /* Two marks in a row: still an OOK recording, and the page says why it stays. */
    sg_put(SGC "/subghz/Ceiling fan/torn.sub","Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
           "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: 300 -300 300 900 -900 300 -300 300 -9000\n");
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));
    subghz_settle(SG_PORTRAIT);
    sg_tap("Ceiling fan");
    LS_CHECK(find_text("damaged",&x,&y));
    sg_tap("torn");
    LS_CHECK(find_text("[ OOK ]",&x,&y) && find_text("Malformed",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));
    subghz_settle(SG_PORTRAIT);
    sg_tap("roller");
    LS_CHECK(find_text("KeeLoq",&x,&y) && find_text("Rolling code",&x,&y));
    /* SEND by key or by finger starts nothing. */
    ls_scr_subghz.key(LS_TK_CHAR,'t');
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(!find_text("Sending",&x,&y) && !find_text("BUSY",&x,&y));
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'b'));
    sg_library_end();
}

LS_CASE(subghz_library_moves_and_deletes_what_is_marked)
{
    sg_library();
    int x,y;
    sg_tap("Garage doors");
    sg_tap("Front");
    sg_tap("SELECT");
    sg_tap("left");
    LS_CHECK(find_text("[x]",&x,&y));
    sg_tap("MOVE");
    LS_CHECK(ls_picker_active());
    picker_find("SAVED");
    ls_picker_key(LS_TK_ENTER,0);
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(!sg_there(SGC "/subghz/Garage doors/Front/left.sub"));
    LS_CHECK(sg_there(SGC "/subghz/left.sub"));
    LS_CHECK(find_text("right",&x,&y) && !find_text("left",&x,&y));
    sg_tap("SELECT");
    sg_tap("right");
    sg_tap("DELETE");
    LS_CHECK(ls_picker_active());
    LS_CHECK(sg_there(SGC "/subghz/Garage doors/Front/right.sub"));
    picker_find("DELETE");
    ls_picker_key(LS_TK_ENTER,0);
    subghz_settle(SG_PORTRAIT);
    LS_CHECK(!sg_there(SGC "/subghz/Garage doors/Front/right.sub"));
    LS_CHECK(find_text("This folder is empty",&x,&y));
    sg_library_end();
}

LS_CASE(subghz_import_takes_in_a_folder_of_the_card)
{
    char t[500];
    sg_library();
    for(int i=0;i<5;i++) {
        char p[200];
        snprintf(p,sizeof(p),SGC "/Repo/Gates/Set %d/g%d.sub",i%2,i);
        snprintf(t,sizeof(t),SG_RAW,433920000ul,500+i);
        sg_put(p,t);
    }
    int x,y;
    sg_tap("IMPORT");
    LS_CHECK(find_text("SD CARD",&x,&y) && find_text("Repo",&x,&y));
    sg_tap("Repo");
    LS_CHECK(find_text("Gates",&x,&y));
    ls_scr_subghz.key(LS_TK_CHAR,'I');subghz_settle(SG_PORTRAIT);
    LS_CHECK(find_text("IMPORT / READY",&x,&y));
    LS_CHECK(find_text("5 signals",&x,&y) && find_text("Can be sent here",&x,&y) && find_text("BY FREQUENCY",&x,&y));
    LS_CHECK(sg_there(SGC "/Repo/Gates/Set 0/g0.sub"));  /* a look changes nothing */
    sg_tap("START");
    LS_CHECK(find_text("IMPORT / DONE",&x,&y));
    LS_CHECK(sg_there(SGC "/subghz/Gates/Set 0/g0.sub") && sg_there(SGC "/subghz/Gates/Set 1/g3.sub"));
    sg_tap("OPEN");
    LS_CHECK(find_text("Gates",&x,&y) && find_text("Set 1",&x,&y) && find_text("3 signals",&x,&y));
    sg_library_end();
}

/* "Can't scroll on the raw list": RAW's files follow a finger drag, as READ's
   and SAVED's do - the touchscreen has no arrow keys - and stay where the
   finger left them. The lift opens nothing. */
LS_CASE(subghz_raw_file_list_follows_a_drag)
{
    char dir[96],p[40][200];
    ls_test_fixture_dir(dir,sizeof(dir),"ls_sg_drag");
    ls_test_rmdir(dir);
    LS_CHECK(ls_test_mkdir(dir)==0);
    for(int i=0;i<40;i++) {
        snprintf(p[i],sizeof(p[i]),"%s/drag%02d.sub",dir,i);
        LS_CHECK(sg_write_sub(p[i],"Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                                   "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: 300 -300\n",
                              1795529400+i*60));
    }
    s_rec_dir=dir;
    subghz_menu();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'2'));
    subghz_settle(SG_PORTRAIT);
    int x,y,tx,ty;
    LS_CHECK(find_text("drag39.sub",&x,&y));     /* newest first */
    LS_CHECK(!find_text("drag00.sub",&x,&y));    /* the oldest is below the end */
    LS_CHECK(find_text("drag35.sub",&tx,&ty));
    rec_watch_sim_finger(true,tx,ty,tx,ty);subghz_draw(SG_PORTRAIT);
    rec_watch_sim_finger(true,tx,ty,tx,ty-20);subghz_draw(SG_PORTRAIT);subghz_draw(SG_PORTRAIT);
    rec_watch_sim_finger(false,0,0,0,0);subghz_draw(SG_PORTRAIT);subghz_draw(SG_PORTRAIT);
    LS_CHECK_MSG(!find_text("drag39.sub",&x,&y),"the list did not follow the finger");
    LS_CHECK(find_text("drag30.sub",&x,&y));
    LS_CHECK(ls_scr_subghz.touch(tx,ty));subghz_draw(SG_PORTRAIT);
    LS_CHECK_MSG(find_text("FILES ON THE CARD",&x,&y),"the lift of the drag opened a file");
    ls_scr_subghz.leave();
    s_rec_dir="/sdcard/rec";
    for(int i=0;i<40;i++)unlink(p[i]);
    rmdir(dir);
}

LS_CASE(rec_and_subghz_share_sources_and_preserve_rtl_frequency)
{
    board_full();
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_RTL);
    rec_set_freq(152600000);
    ls_scr_rec.enter();
    tui_rect pane={1,2,46,63};fresh();grid_for(pane);
    ls_scr_rec.draw(&g_sf,pane);
    /* REC hosts SUB-GHZ, which opens on its menu; the radio is not a key on
       any of its pages now - R is, here as in every app - and READ is the
       page that names the receiver. */
    int x,y;LS_CHECK(find_text("RECORD RAW",&x,&y));
    LS_CHECK(!find_text("RADIO",&x,&y));
    LS_CHECK(read_page(&ls_scr_rec));
    fresh();ls_scr_rec.draw(&g_sf,pane);
    LS_CHECK(find_text("RTL-SDR OOK",&x,&y));
    /* RADIO opens the list every app has, in the same order everywhere, so
       a row's place says which radio it is. The three that capture raw
       signal go to SUB-GHZ's receiver; the rest record what they measure. */
    ls_scr_rec.key(LS_TK_CHAR,'r');
    LS_CHECK(ls_picker_active());
    LS_EQ_INT(rec_watch_source(),REC_SOURCE_RTL);   /* not until it is chosen */
    picker_radio(LS_RSEL_CC1101);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_watch_source(),REC_SOURCE_CC1101);
    LS_EQ_INT(rec_get_freq(),433920000);
    fresh();ls_scr_rec.draw(&g_sf,pane);
    LS_CHECK(find_text("CC1101 OOK",&x,&y));
    /* A running watch refuses the change, and says so rather than moving. */
    ls_scr_rec.key(LS_TK_CHAR,'w');
    LS_CHECK(rec_watch_enabled());
    ls_scr_rec.key(LS_TK_CHAR,'r');
    LS_CHECK(!ls_picker_active());
    LS_EQ_INT(rec_watch_source(),REC_SOURCE_CC1101);
    fresh();ls_scr_rec.draw(&g_sf,pane);
    LS_CHECK(find_text("Stop WATCH before changing radio",&x,&y));
    ls_scr_rec.key(LS_TK_CHAR,'w');
    LS_CHECK(!rec_watch_enabled());
    /* The LoRa chip is on the list now that the archive can describe what
       it hears and the runtime can feed it; it is also the only one of the
       three that can transmit, which is what makes replay possible at all. */
    ls_scr_rec.key(LS_TK_CHAR,'r');
    LS_CHECK(ls_picker_active());
    picker_radio(LS_RSEL_LORA);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_watch_source(),REC_SOURCE_SX1262);
    fresh();ls_scr_rec.draw(&g_sf,pane);
    LS_CHECK(find_text("SX1262",&x,&y));
    /* And back to the RTL, which still remembers where it was pointed. Each
       receiver keeps its own frequency; sharing one meant switching to the
       CC1101 at a VHF frequency it cannot reach and back again to find the
       RTL retuned to 433. */
    ls_scr_rec.key(LS_TK_CHAR,'r');
    LS_CHECK(ls_picker_active());
    picker_radio(LS_RSEL_SDR_RTL);
    LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_EQ_INT(rec_watch_source(),REC_SOURCE_RTL);
    LS_EQ_INT(rec_get_freq(),152600000);
    /* The choice outlives the screen: SUB-GHZ's receiver is saved. */
    LS_EQ_INT(ls_rsel_saved(LS_RSEL_SUBGHZ_READ),LS_RSEL_SDR_RTL);
    ls_scr_rec.leave();
    board_usual();
}

LS_CASE(rec_all_metadata_sources_select_and_record_without_sdr_claim)
{
    /* The radios that record what they measure, as CSV through JOURNAL. The
       HackRF is not one: it captures, as the RTL-SDR does. */
    const ls_rsel_radio_t radios[]={LS_RSEL_NRF24,LS_RSEL_NFC,LS_RSEL_WIFI,LS_RSEL_BLE};
    const ls_field_source_t sources[]={LS_FIELD_NRF24,LS_FIELD_NFC,LS_FIELD_WIFI,LS_FIELD_BLE};
    board_full();
    LS_CHECK(ls_scr_rec.radio==NULL);
    for(int i=0;i<4;i++) {
        ls_field_record(false);
        ls_scr_rec.enter(); ls_scr_rec.key(LS_TK_CHAR,'u');
        LS_CHECK(ls_picker_active());
        picker_radio(radios[i]);
        ls_picker_key(LS_TK_ENTER,0);
        ls_field_state_t state; ls_field_snapshot(&state);
        LS_EQ_INT(state.sample.source,sources[i]);
        fresh();draw_pane(&ls_scr_rec,PANES[1]);
        ls_scr_rec.key(LS_TK_CHAR,'c');
        LS_CHECK(ls_field_recording());
        ls_scr_rec.key(LS_TK_CHAR,'u'); LS_CHECK(!ls_picker_active());
        LS_CHECK(!ls_field_source(LS_FIELD_RTL));
        fresh();draw_pane(&ls_scr_rec,PANES[1]);
        ls_scr_rec.key(LS_TK_CHAR,'c'); LS_CHECK(!ls_field_recording());
        ls_scr_rec.leave();
    }
    ls_scr_rec_tools();
    board_usual();
}

static unsigned id_started, id_cancelled;
static bool id_ready;
static int id_cookie;

esp_err_t ls_sigid_start(unsigned radio, uint64_t hz, unsigned ms, bool direct, ls_sigid_job_t **job)
{
    (void)hz;
    LS_EQ_UINT(ms, 600);
    LS_CHECK(!direct);
    id_started = radio;
    *job = (ls_sigid_job_t *)&id_cookie;
    return ESP_OK;
}

bool ls_sigid_poll(ls_sigid_job_t **job, sigid_result_t *out, esp_err_t *err)
{
    if (!id_ready) return false;
    *job = NULL;
    *err = ESP_OK;
    *out = (sigid_result_t){.center_hz = 915300000, .modulation = SIGID_LORA, .count = 1};
    strcpy(out->top[0].label, "Test chirp");
    return true;
}

void ls_sigid_cancel(ls_sigid_job_t **job) { id_cancelled++; *job = NULL; }
const char *ls_sigid_reason(esp_err_t err) { return "capture failed"; }

LS_CASE(falls_identify_follows_the_sdr_and_cancels_on_leave)
{
    board_full();
    const ls_rsel_radio_t radios[] = {LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF};
    for (int k = 0; k < 2; k++) {
        ls_rsel_set(LS_RSEL_WATERFALL, radios[k]);
        ls_scr_falls.enter();
        fresh(); draw_pane(&ls_scr_falls, PANES[0]);
        int x, y;
        LS_CHECK(!find_text("IDENTIFY", &x, &y));      /* in the sheet, not on the page */
        LS_CHECK(ls_scr_falls.key(LS_TK_MENU, 0));
        fresh(); draw_pane(&ls_scr_falls, PANES[0]);
        LS_CHECK(find_text("IDENTIFY", &x, &y));
        LS_CHECK(ls_scr_falls.key(LS_TK_ESC, 0));
        int stops = ls_test_wf_releases, pumps = ls_test_wf_pumps;
        id_ready = false;
        ls_scr_falls.key(LS_TK_CHAR, 'i');
        LS_EQ_UINT(id_started, k ? LS_TM_RADIO_HACKRF : LS_TM_RADIO_RTL);
        fresh(); draw_pane(&ls_scr_falls, PANES[0]);
        LS_CHECK(ls_test_wf_pumps > pumps);
        LS_EQ_INT(stops, ls_test_wf_releases);
        if (k) {
            id_ready = true;
            fresh(); draw_pane(&ls_scr_falls, PANES[0]);
            LS_CHECK(find_text("Test chirp", &x, &y));
        }
        unsigned before = id_cancelled;
        ls_scr_falls.leave();
        LS_EQ_UINT(id_cancelled, before + !k);
    }
    board_usual();
}

LS_CASE(falls_square_identify_is_only_in_the_sheet)
{
    board_full();
    ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_SDR_RTL);
    ls_rsel_set(LS_RSEL_FM, LS_RSEL_SDR_RTL);
    ls_scr_falls.enter();
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_claim(LS_WF_OWNER_FM, "Test spectrum");
    const ls_wf_feed_t feed = {.center_hz = 150000000, .span_hz = 240000, .live = true};
    float bins[64] = {0};
    ls_wf_preview(LS_WF_OWNER_FM, bins, 64, &feed);
    ls_btn_deck_set(true);
    ls_btn_clear_hits();
    fresh(); draw_pane(&ls_scr_falls, tui_rect_make(0, 0, 48, 28));

    int x, y;
    const char *const face[] = {"COLOURS", "CONTRAST", "SPLIT", "DETAIL", "SPEED", "ZOOM", "HOLD", "TUNE"};
    const char *const direct[] = {"RADIO", "FREQ", "VIEW", "RANGE"};
    for (size_t i = 0; i < sizeof(direct) / sizeof(direct[0]); i++)
        LS_CHECK_MSG(find_text(direct[i], &x, &y) && y >= 23, "%s outside the bottom row", direct[i]);
    for (size_t i = 0; i < sizeof(face) / sizeof(face[0]); i++)
        LS_CHECK_MSG(!find_text(face[i], &x, &y), "%s covering the picture", face[i]);
    LS_CHECK(ls_scr_falls.touch(30, 12));
    fresh(); draw_pane(&ls_scr_falls, tui_rect_make(0, 0, 48, 28));
    LS_CHECK(find_text("TUNE", &x, &y) && y < 4);
    LS_CHECK(ls_scr_falls.key(LS_TK_MENU,0));
    bool zoom=false, colour=false, identify=false;
    for (int k=0;k<36;k++) {
        fresh(); draw_pane(&ls_scr_falls, tui_rect_make(0, 0, 48, 28));
        zoom |= find_text("ZOOM",&x,&y);
        colour |= find_text("COLOURS",&x,&y);
        identify |= find_text("IDENTIFY",&x,&y) || find_text("ID",&x,&y);
        LS_CHECK(ls_scr_falls.key(LS_TK_RIGHT,0));
    }
    LS_CHECK(zoom && colour && identify);

    /* Press the actual tray key, whose short square caption is ID. */
    bool identified = false;
    for (int k=0;k<36 && !identified;k++) {
        fresh(); draw_pane(&ls_scr_falls, tui_rect_make(0, 0, 48, 28));
        for (y=4;y<28;y++) {
            if (!row_word("IDENTIFY",y,&x) && !row_word("ID",y,&x)) continue;
            id_ready = false;
            id_started = 0;
            LS_CHECK(ls_scr_falls.touch(x,y));
            LS_EQ_UINT(id_started, LS_TM_RADIO_RTL);
            identified = true;
            break;
        }
        if (!identified) LS_CHECK(ls_scr_falls.key(LS_TK_RIGHT,0));
    }
    LS_CHECK(identified);
    LS_CHECK(ls_scr_falls.key(LS_TK_ESC,0));
    ls_btn_clear_hits();
    fresh(); draw_pane(&ls_scr_falls, tui_rect_make(0, 0, 48, 28));
    LS_CHECK(!find_text("IDENTIFY", &x, &y));
    for (int i = 0; i < ls_btn_deck_count(); i++)
        LS_CHECK(strcmp(ls_btn_deck_at(i)->label, "CNTRST"));

    ls_scr_falls.leave();
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_btn_deck_set(false);
    ls_btn_clear_hits();
    board_usual();
}

LS_CASE(falls_all_radio_data_views_release_spectrum_and_preserve_recording_source)
{
    int64_t old_time=esp_timer_get_time();
    ls_shim_time_set(1000000);
    /* The radios with a data view rather than a spectrum; the SDRs and the
       LoRa chip draw one. */
    const ls_rsel_radio_t radios[]={LS_RSEL_CC1101,LS_RSEL_GPS,LS_RSEL_NRF24,LS_RSEL_NFC,LS_RSEL_WIFI,LS_RSEL_BLE};
    const ls_field_source_t fields[]={LS_FIELD_CC1101,LS_FIELD_NONE,LS_FIELD_NRF24,LS_FIELD_NFC,LS_FIELD_WIFI,LS_FIELD_BLE};
    board_full();
    ls_field_record(false);
    LS_CHECK(ls_scr_falls.radio==NULL);
    for(int i=0;i<6;i++) {
        ls_scr_falls.enter();
        LS_CHECK(ls_scr_falls.key(LS_TK_CHAR,'r'));
        picker_radio(radios[i]);
        ls_picker_key(LS_TK_ENTER,0);
        ls_field_sample_t sample;ls_field_sample_snapshot(&sample);
        LS_EQ_INT(sample.source,fields[i]);
        int pumps=ls_test_wf_pumps;
        fresh(); draw_pane(&ls_scr_falls,PANES[1]);
        LS_EQ_INT(pumps,ls_test_wf_pumps);
        int id_x, id_y;
        LS_CHECK(!find_text("IDENTIFY", &id_x, &id_y));
        LS_CHECK(!ls_scr_falls.key(LS_TK_CHAR,'w'));
        LS_CHECK(!ls_scr_falls.key(LS_TK_CHAR,'t'));
        LS_CHECK(!ls_scr_falls.key(LS_TK_CHAR,'n'));
        LS_EQ_INT(0,escaped(PANES[1]));
        if(i==1) {
            int x,y;
            LS_CHECK(find_text("No GSV reports received",&x,&y));
            s_gps_sat_view=true;
            fresh();draw_pane(&ls_scr_falls,PANES[1]);
            LS_CHECK(find_text("38 dB-Hz",&x,&y));
            LS_CHECK(find_text("ID 7",&x,&y));
            LS_CHECK(find_text("@ selected",&x,&y));
            LS_CHECK(find_text("rim=0 mid=45",&x,&y));
            LS_CHECK(ls_scr_falls.key(LS_TK_CHAR,'j'));
            fresh();draw_pane(&ls_scr_falls,PANES[1]);
            LS_CHECK(find_text("ID 9",&x,&y));
            LS_CHECK(ls_scr_falls.key(LS_TK_CHAR,'k'));
            fresh();draw_pane(&ls_scr_falls,PANES[1]);
            LS_CHECK(find_text("ID 7",&x,&y));
            LS_CHECK(find_text("NEXT",&x,&y));
            LS_CHECK(ls_scr_falls.touch(x,y));
            fresh();draw_pane(&ls_scr_falls,PANES[1]);
            LS_CHECK(find_text("ID 9",&x,&y));
            LS_CHECK(find_text("PREV",&x,&y));
            LS_CHECK(ls_scr_falls.touch(x,y));
            fresh();draw_pane(&ls_scr_falls,PANES[1]);
            LS_CHECK(find_text("ID 7",&x,&y));
            for(int pane=0;pane<N_PANES;pane++) {
                fresh();draw_pane(&ls_scr_falls,PANES[pane]);
                LS_EQ_INT(0,escaped(PANES[pane]));
            }
            s_gps_sat_view=false;
        }
        ls_scr_falls.leave();
    }
    LS_CHECK(ls_test_wf_releases>=12);
    /* The data view chosen last is where FALLS opens next time. */
    ls_scr_falls.enter();
    ls_field_sample_t sample;ls_field_sample_snapshot(&sample);
    LS_EQ_INT(sample.source,LS_FIELD_BLE);
    ls_scr_falls.leave();
    ls_field_source(LS_FIELD_CC1101);ls_field_record(true);
    ls_scr_falls.enter();ls_scr_falls.key(LS_TK_CHAR,'r');
    picker_radio(LS_RSEL_NRF24);
    ls_picker_key(LS_TK_ENTER,0);
    ls_field_sample_snapshot(&sample);
    LS_EQ_INT(sample.source,LS_FIELD_CC1101);
    LS_CHECK(ls_field_recording());
    ls_field_record(false);ls_scr_falls.leave();
    board_usual();
    ls_shim_time_set(old_time);
}

LS_CASE(sky_instrument_has_ascii_references_selection_and_stale_guard)
{
    int64_t old=esp_timer_get_time();ls_shim_time_set(1000000);
    ls_gps_state_t g={0};g.last_gsv_us=1000000;g.sat_count=2;
    g.sats[0]=(ls_gps_sat_t){.prn=7,.azimuth=90,.elevation=45,.snr=38,.used=true};
    g.sats[1]=(ls_gps_sat_t){.prn=9};
    fresh();ls_skyview_draw(&g_sf,PANES[1],&g,0);
    int x,y;
    LS_CHECK(find_text("ID 7",&x,&y));LS_CHECK(find_text("USED in fix",&x,&y));
    LS_CHECK(find_text("AZ 090 deg true  EL 45 deg",&x,&y));
    LS_CHECK(find_text("C/N0 38 dB-Hz",&x,&y));
    LS_CHECK(find_text("MARK ID  AZdeg ELdeg CN0dBHz FIX",&x,&y));
    LS_CHECK(y > PANES[1].y + 25);
    for(int row=PANES[1].y;row<PANES[1].y+PANES[1].h;row++)
        for(int col=PANES[1].x;col<PANES[1].x+PANES[1].w;col++)
            LS_CHECK((unsigned char)g_back[row*W+col].ch<=127);
    fresh();ls_skyview_draw(&g_sf,PANES[1],&g,1);
    LS_CHECK(find_text("ID 9",&x,&y));LS_CHECK(find_text("AZ/EL unreported",&x,&y));
    LS_CHECK(find_text("not tracked",&x,&y));
    LS_CHECK(find_text("---    --     --",&x,&y));
    ls_shim_time_set(4000001);fresh();ls_skyview_draw(&g_sf,PANES[1],&g,0);
    LS_CHECK(find_text("STALE",&x,&y));LS_CHECK(!find_text("ID 7",&x,&y));
    ls_shim_time_set(old);
}

/* The F-keys are the tab strip's on HOME too (issue 34): none of them moves
   HOME out of the open group, and its key row does not offer them. */
LS_CASE(home_leaves_the_function_keys_to_the_tab_strip)
{
    apps_once();
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(5);
    for (int k = LS_TK_F1; k <= LS_TK_F8; k++) LS_CHECK(!ls_scr_home.key((ls_tk_t)k, 0));
    fresh();draw_pane(&ls_scr_home,PANES[0]);
    int x,y;LS_CHECK(find_tile_text("NOTES",&x,&y));
    for (const char *h = ls_scr_home.hint; *h; h++) LS_CHECK(!(h[0]=='F' && h[1]>='1' && h[1]<='9'));
}

LS_CASE(home_function_groups_numeric_launch_and_compass_rotation_policy)
{
    apps_once();
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(5);
    fresh();draw_pane(&ls_scr_home,PANES[0]);
    int x,y;LS_CHECK(!find_text("PAGE",&x,&y));
    LS_EQ_INT(ls_btn_hit_slot(PANES[0].x+5,PANES[0].y+PANES[0].h-2,LS_BTN_SLOT_QUICK),-1);
    /* Slot 2 is the second tile of the open group, wherever the group's
       membership has got to: the same place RIGHT then ENTER lands. */
    ls_anim_cancel();
    LS_CHECK(ls_tui_router_key(LS_TK_RIGHT,0));
    LS_CHECK(ls_tui_router_key(LS_TK_ENTER,0));
    const int by_navigation = ls_tui_screen_current();
    LS_EQ_INT(by_navigation, ls_tui_screen_index_of(&ls_scr_notes));
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(5);
    LS_CHECK(ls_tui_router_key(LS_TK_CHAR,'2'));
    LS_EQ_INT(by_navigation,ls_tui_screen_current());
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_labs));
    LS_CHECK(ls_tui_screen_holds_rotation());
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    LS_CHECK(!ls_tui_screen_holds_rotation());
    LS_CHECK(!ls_scr_home.key(LS_TK_CHAR,']'));
}

/* Paging fixtures below are not apps and do not need a real contract, but
   registration refuses a descriptor without one - which is the point of it.
   One shared stand-in keeps the paging cases about paging. */
static const ls_app_doc_t k_fixture_doc = {
    .purpose = "A registration stand-in used only to fill the app directory "
               "while a paging case counts pages.",
    .records = LS_APP_RECORDS_NOTHING,
    .gps     = LS_APP_GPS_UNUSED,
};

LS_CASE(home_folder_folds_children_and_opens_by_key_and_touch)
{
    apps_once();
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    int x,y;
    for(int p=0;p<2;p++) {
        home_group(7);
        fresh();draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_tile_text("ADVANCED",&x,&y));
        LS_CHECK(find_tile_text("[+",&x,&y));
        LS_CHECK(!find_tile_text("DIAG",&x,&y));
        LS_CHECK(ls_scr_home.key(LS_TK_CHAR,'a'));
        LS_CHECK(ls_scr_home.key(LS_TK_ENTER,0));
        LS_EQ_INT(ls_tui_screen_index_of(&ls_scr_home),ls_tui_screen_current());
        fresh();draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_text("SYSTEM / ADVANCED",&x,&y));
        LS_CHECK(find_tile_text("DIAG",&x,&y));
        LS_CHECK(ls_scr_home.touch(x,y));
        LS_EQ_INT(ls_tui_screen_current(),ls_tui_screen_index_of(&ls_scr_diag));
        ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
        ls_anim_cancel();
        fresh();draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_text("< BACK",&x,&y));
        LS_CHECK(ls_scr_home.touch(x,y));
        fresh();draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_tile_text("ADVANCED",&x,&y));
        LS_CHECK(!find_tile_text("DIAG",&x,&y));
        LS_CHECK(ls_scr_home.key(LS_TK_ESC,0));
        fresh();draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(!find_text("< BACK",&x,&y));
        LS_CHECK(find_text("ALL APPS",&x,&y));
    }
}

LS_CASE(home_places_installed_card_apps_in_their_named_groups_and_folders)
{
    apps_once();
    /* Card apps the layout names land where it names them, marked as the
       card's; a folder with nothing in it stays out of sight until one does. */
    static const ls_app_t card[]={
        {.id="wifi_survey",.name="WIFI SURVEY",.cat=LS_APP_USER,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="bughunt",.name="BUGHUNT",.cat=LS_APP_USER,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="dice",.name="DICE",.cat=LS_APP_USER,.screen=&ls_scr_fm,.doc=&k_fixture_doc}};
    int x,y;
    ls_app_register(&card[0]);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(4);
    fresh();draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(find_tile_text("WIFI SURVEY",&x,&y));
    LS_CHECK(find_tile_text("[SD]",&x,&y));
    home_group(3);
    fresh();draw_pane(&ls_scr_home,PANES[0]);
    LS_CHECK(!find_tile_text("BUGHUNT",&x,&y));
    ls_app_register(&card[1]);
    fresh();draw_pane(&ls_scr_home,PANES[0]);
    LS_CHECK(find_tile_text("BUGHUNT",&x,&y));
    LS_CHECK(!find_tile_text("WIFI SURVEY",&x,&y));
    home_group(8);
    fresh();draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(!find_tile_text("GAMES",&x,&y));
    ls_app_register(&card[2]);
    fresh();draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(find_tile_text("GAMES",&x,&y));
    LS_CHECK(!find_tile_text("DICE",&x,&y));
    ls_scr_home.key(LS_TK_CHAR,'g');
    ls_scr_home.key(LS_TK_ENTER,0);
    fresh();draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(find_text("USER / GAMES",&x,&y));
    LS_CHECK(find_text("DICE",&x,&y));
    for(int i=0;i<3;i++) ls_app_unregister(card[i].id);
    home_group(1);
}

LS_CASE(a_folded_tile_name_keeps_both_lines_on_a_short_tile)
{
    /* The square handheld's HOME: seven rows inside a tile, none for a subtitle. */
    static const ls_tile_t t[]={{"MESH","lora",LS_ICON_MESH,TUI_CYAN,false},
        {"MESH LANGUAGES","translator",LS_ICON_WAVE,TUI_MAGENTA,false},
        {"BLE EXPLORER","who is near",LS_ICON_CHIP,TUI_BLUE,false},
        {"NOTES","pages",LS_ICON_GEAR,TUI_YELLOW,false},{"MAP","charts",LS_ICON_MAP,TUI_GREEN,false},{"FM","",LS_ICON_WAVE,TUI_YELLOW,false}};
    int x,y,x2,y2;
    fresh();
    ls_tile_grid(&g_sf,tui_rect_make(0,0,42,20),t,6,-1);
    LS_CHECK(find_text("LANGUAGES",&x,&y));
    LS_CHECK(find_text("EXPLORER",&x,&y) && find_text("BLE",&x2,&y2) && y2==y-1);
    LS_CHECK(!find_text("lora",&x,&y));                     /* a short name has no second line there */
    LS_CHECK(find_text("NOTES",&x,&y));
}

LS_CASE(home_card_app_sits_in_the_group_it_names)
{
    apps_once();
    static const ls_app_t card={.id="cardlab",.name="RF LAB",.cat=LS_APP_USER,.screen=&ls_scr_fm,
                                .doc=&k_fixture_doc,.group=LS_APP_GROUP_FIELD};
    int x,y;
    ls_app_register(&card);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(2);
    fresh();draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(!find_text("RF LAB",&x,&y));
    home_group(5);
    fresh();draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(find_tile_text("RF LAB",&x,&y));
    LS_CHECK(find_text("[SD]",&x,&y));
    ls_app_unregister(card.id);
    home_group(1);
}

LS_CASE(home_later_page_returns_and_sky_landscape_has_referenced_table)
{
    apps_once();
    static const ls_app_t extra[]={
        {.id="page-a",.name="TEST A",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="page-b",.name="TEST B",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="page-c",.name="TEST C",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc}};
    for(int i=0;i<3;i++)ls_app_register(&extra[i]);
    /* Apps no line names land in SYSTEM > ADVANCED, which then pages. */
    home_group(1);
    const tui_rect small={1,2,30,26};
    fresh();draw_pane(&ls_scr_home,small);
    home_group(7);
    ls_scr_home.key(LS_TK_CHAR,'a');
    ls_scr_home.key(LS_TK_ENTER,0);
    fresh();draw_pane(&ls_scr_home,small);
    ls_scr_home.key(LS_TK_PGDN,0);
    fresh();draw_pane(&ls_scr_home,small);
    int x,y;LS_CHECK(find_text("2 OF",&x,&y));
    /* Whichever app leads page 2; the page is what has to survive. */
    ls_scr_home.key(LS_TK_CHAR,'1');
    LS_CHECK(ls_tui_screen_current()!=ls_tui_screen_index_of(&ls_scr_home));
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    fresh();draw_pane(&ls_scr_home,small);
    LS_CHECK(find_text("2 OF",&x,&y));
    home_group(6);
    fresh();draw_pane(&ls_scr_home,small);
    LS_CHECK(!find_text("< PAGE",&x,&y));
    int64_t old=esp_timer_get_time();ls_shim_time_set(1000000);
    ls_gps_state_t g={0};g.last_gsv_us=1000000;g.sat_count=1;
    g.sats[0]=(ls_gps_sat_t){.prn=7,.azimuth=90,.elevation=45,.snr=38,.used=true};
    fresh();ls_skyview_draw(&g_sf,PANES[0],&g,0);
    LS_CHECK(find_text("NORTH-UP",&x,&y));
    LS_CHECK(find_text("AZdeg ELdeg CN0dBHz FIX",&x,&y));
    LS_CHECK(find_text("Green USED",&x,&y));
    ls_shim_time_set(old);
}

LS_CASE(home_portrait_pager_has_large_touch_targets_and_no_function_labels)
{
    apps_once();
    const tui_rect small={1,2,34,41};
    static const ls_app_t extra[]={
        {.id="touch-a",.name="TOUCH A",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="touch-b",.name="TOUCH B",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="touch-c",.name="TOUCH C",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="touch-d",.name="TOUCH D",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="touch-e",.name="TOUCH E",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc},
        {.id="touch-f",.name="TOUCH F",.cat=LS_APP_EXTRA,.screen=&ls_scr_fm,.doc=&k_fixture_doc}};
    for(int i=0;i<6;i++)ls_app_register(&extra[i]);
    home_group(7);ls_scr_home.key(LS_TK_CHAR,'a');ls_scr_home.key(LS_TK_ENTER,0);
    fresh();draw_pane(&ls_scr_home,small);
    int x,y;LS_CHECK(!find_text("F1",&x,&y));LS_CHECK(!find_text("F5",&x,&y));
    LS_CHECK(find_text("PAGE >",&x,&y));
    /* PAGE > is the last key on the bottom bar, BACK the first. */
    int hits=0,hitx=-1,hity=-1;
    for(int row=small.y;row<small.y+small.h;row++)for(int col=small.x;col<small.x+small.w;col++)
        if(ls_btn_hit(col,row)==3){hits++;hitx=col;hity=row;}
    LS_CHECK(hits>=40);LS_CHECK(hity>small.y+small.h/2);LS_CHECK(ls_scr_home.touch(hitx,hity));
    fresh();draw_pane(&ls_scr_home,small);LS_CHECK(find_text("2 OF",&x,&y));
}

/* QUICK under the groups: MUTE as shipped, flipped in place, and the app
   last opened from HOME at its head the next time, by touch or the keys. */
LS_CASE(home_quick_strip_mutes_and_remembers_the_last_app)
{
    apps_once();
    const int home = ls_tui_screen_index_of(&ls_scr_home);
    ls_tui_screen_show(home);
    ls_anim_cancel();
    while (ls_scr_home.key(LS_TK_ESC, 0)) {}
    int x, y, qx, qy;
    s_audio_muted = false;
    fresh(); draw_pane(&ls_scr_home, PANES[1]);
    LS_CHECK(find_text("QUICK", &qx, &qy));
    LS_CHECK(find_text("SOUND ON", &x, &y));
    LS_CHECK(y > qy);
    LS_CHECK(ls_scr_home.touch(x, y));
    LS_CHECK(s_audio_muted);
    LS_EQ_INT(home, ls_tui_screen_current());
    fresh(); draw_pane(&ls_scr_home, PANES[1]);
    LS_CHECK(find_text("SOUND OFF", &x, &y));
    LS_CHECK(!find_text("MUTED", &qx, &qy));
    LS_CHECK(!row_word("OFF", qy, &qx));
    LS_CHECK(ls_scr_home.touch(x, y));
    LS_CHECK(!s_audio_muted);

    home_group(5);
    fresh(); draw_pane(&ls_scr_home, PANES[1]);
    LS_CHECK(find_text("NOTES", &x, &y));
    LS_CHECK(ls_scr_home.touch(x, y - 2));
    const int notes = ls_tui_screen_current();
    LS_CHECK(notes != home);
    ls_tui_screen_show(home);
    ls_anim_cancel();
    while (ls_scr_home.key(LS_TK_ESC, 0)) {}
    fresh(); draw_pane(&ls_scr_home, PANES[1]);
    LS_CHECK(find_text("QUICK", &qx, &qy));
    LS_CHECK(find_text("NOTES", &x, &y));
    LS_CHECK(y > qy);
    /* RADIO is in the first column. DOWN from it reaches the first recent app. */
    LS_CHECK(ls_scr_home.key(LS_TK_CHAR, 'r'));
    for (int i = 0; i < 4; i++) ls_scr_home.key(LS_TK_DOWN, 0);
    LS_CHECK(ls_scr_home.key(LS_TK_ENTER, 0));
    LS_EQ_INT(notes, ls_tui_screen_current());
    ls_tui_screen_show(home);
    ls_anim_cancel();
}

LS_CASE(home_all_apps_shows_group_subtitles_and_escape_returns_to_groups)
{
    apps_once();
    const tui_rect pane = PANES[1];
    int x = 0, y = 0, sx = 0, sy = 0;
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(1);
    LS_CHECK(ls_scr_home.key(LS_TK_ESC, 0));
    LS_CHECK(ls_scr_home.key(LS_TK_CHAR, '/'));
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(!ls_picker_active());
    LS_CHECK(find_text("ALL APPS", &x, &y) && y == pane.y);
    LS_CHECK(find_text("< BACK", &x, &y));
    LS_CHECK(find_tile_text("ADSB", &x, &y));
    LS_CHECK(find_tile_text("RADIO", &sx, &sy));
    LS_EQ_INT(sy, y + 1);
    LS_EQ_INT(ls_tile_hit(sx, sy), ls_tile_hit(x, y));

    LS_CHECK(ls_scr_home.key(LS_TK_ESC, 0));
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(find_tile_text("RADIO", &x, &y));
    LS_CHECK(find_tile_text("SIGNALS", &x, &y));
    LS_CHECK(find_text("FIND", &x, &y));
    LS_CHECK(!find_text("< BACK", &x, &y));
}

LS_CASE(home_all_apps_pages_from_the_first_letter_range_to_the_last)
{
    apps_once();
    static char ids[40][8], names[40][8];
    for (int i = 0; i < 40; i++) {
        snprintf(ids[i], sizeof(ids[i]), "zz%02d", i);
        snprintf(names[i], sizeof(names[i]), "ZZ %02d", i);
        const ls_app_t app = {.id = ids[i], .name = names[i], .cat = LS_APP_USER,
                              .screen = &ls_scr_fm, .doc = &k_fixture_doc};
        LS_CHECK(ls_app_register(&app) >= 0);
    }
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(1);
    LS_CHECK(ls_scr_home.key(LS_TK_ESC, 0));
    int x = 0, y = 0;
    const tui_rect pane = PANES[1];
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(find_text("FIND", &x, &y));
    LS_CHECK(ls_scr_home.touch(x, y));
    fresh(); draw_pane(&ls_scr_home, pane);
    char count[24];
    snprintf(count, sizeof(count), "%d APPS", ls_app_count() - 1);  /* HOME excludes itself. */
    LS_CHECK(find_text(count, &x, &y) && y == pane.y);
    LS_CHECK(find_text("A - ", &x, &y) && y == pane.y);
    LS_CHECK(find_tile_text("ADSB", &x, &y));
    LS_CHECK(!find_tile_text("ZZ 39", &x, &y));
    LS_CHECK(find_text("1 OF", &x, &y));
    LS_CHECK(find_text("< PAGE", &x, &y));
    LS_CHECK(ls_scr_home.touch(x, y));
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(find_text("Z", &x, &y) && y == pane.y);
    LS_CHECK(find_tile_text("ZZ 39", &x, &y));
    LS_CHECK(!find_tile_text("ADSB", &x, &y));
    LS_CHECK(ls_scr_home.key(LS_TK_PGDN, 0));
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(find_tile_text("ADSB", &x, &y));
    LS_CHECK(ls_scr_home.key(LS_TK_CHAR, '/'));
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(find_tile_text("SIGNALS", &x, &y));
    for (int i = 0; i < 40; i++) LS_CHECK(ls_app_unregister(ids[i]));
}

static void toggle_home_receiver(tui_rect pane)
{
    int x = 0, y = 0;
    LS_CHECK(ls_scr_home.key(LS_TK_MENU, 0));
    fresh(); ls_picker_draw(&g_sf, pane);
    LS_CHECK(find_text("Receiver panel", &x, &y));
    LS_CHECK(ls_picker_touch(x, y));
    ls_opt_close();
}

LS_CASE(home_receiver_off_keeps_tiles_above_quick_and_quick_above_the_bar)
{
    apps_once();
    const tui_rect pane = PANES[1];
    int x = 0, y = 0, quick_y = 0, bar_y = 0;
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
    home_group(1);
    LS_CHECK(ls_scr_home.key(LS_TK_ESC, 0));
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(find_text("ADS-B RATE", &x, &y));
    toggle_home_receiver(pane);
    fresh(); draw_pane(&ls_scr_home, pane);
    LS_CHECK(!find_text("ADS-B RATE", &x, &y));
    LS_CHECK(find_text("QUICK", &x, &quick_y));
    LS_CHECK(find_text("FIND", &x, &bar_y));

    int last_tile = -1;
    for (int row = pane.y; row < quick_y; row++) {
        for (int col = pane.x; col < pane.x + pane.w; col++) {
            if (ls_tile_hit(col, row) >= 0) last_tile = row;
        }
    }
    LS_CHECK(last_tile >= pane.y);
    LS_CHECK(quick_y - last_tile - 1 < 12);
    /* QUICK's frame ends immediately above the first row of the button. */
    while (bar_y > pane.y && ls_btn_hit(x, bar_y - 1) >= 0) bar_y--;
    LS_EQ_INT(bar_y - quick_y, LS_ICON_ROWS + 4);
    toggle_home_receiver(pane);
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

LS_CASE(keyboard_light_toggle_is_applied_and_stored)
{
    for(int orientation=0;orientation<2;orientation++) {
        settings_open("POWER",PANES[orientation]);
        int x,y;LS_CHECK(find_text("Keyboard light",&x,&y));
        bool before=settings_get_keyboard_light();
        LS_CHECK(ls_scr_settings.touch(x,y));
        LS_CHECK(settings_get_keyboard_light()!=before);
    }
}

LS_CASE(receiver_arrows_tune_but_lists_keep_navigation)
{
    ls_radio_panel_t panel={.focus=-1};
    ls_radio_view_t view={.fm=true,.frequency=100000000,.mode="NFM"};
    LS_EQ_INT(ls_radio_panel_key(&panel,&view,LS_TK_LEFT,0),'[');
    LS_EQ_INT(ls_radio_panel_key(&panel,&view,LS_TK_RIGHT,0),']');
    panel.lists=true; panel.count=3;panel.selected=1;
    LS_EQ_INT(ls_radio_panel_key(&panel,&view,LS_TK_DOWN,0),0);
    LS_EQ_INT(panel.selected,2);
    LS_EQ_INT(ls_radio_panel_key(&panel,&view,LS_TK_RIGHT,0),0);
}
LS_CASE(partial_button_rows_are_centered_with_matching_hits)
{
    fresh();grid_for(tui_rect_make(0,5,34,41));
    ls_btn_t b[]={{"ONE",NULL,0,false,false},{"TWO",NULL,0,false,false},
        {"THREE",NULL,0,false,false},{"FOUR",NULL,0,false,false},{"FIVE",NULL,0,false,false}};
    tui_rect bar=tui_rect_make(0,15,34,10);
    ls_btn_bar_raised(&g_sf,bar,b,5,-1);
    for(int row=17;row<=22;row+=5) {
        int left=-1,right=-1;
        for(int x=0;x<34;x++)if(ls_btn_hit(x,row)>=0){if(left<0)left=x;right=x;}
        LS_CHECK(left>=0);
        LS_CHECK(abs(left-(33-right))<=1);
    }
}
LS_CASE(adsb_portrait_always_offers_map_home_and_radar_view)
{
    const tui_rect pane={0,5,34,41};fresh();grid_for(pane);
    ls_scr_adsb.draw(&g_sf,pane);
    int x,y;
    LS_CHECK(find_text("MAP",&x,&y));
    LS_CHECK(find_text("SET HOME",&x,&y));
    LS_CHECK(find_text("RADIO",&x,&y));
    /* MAP ONLY is V; R is RADIO, as in every app. */
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR,'v'));
    fresh();grid_for(pane);ls_scr_adsb.draw(&g_sf,pane);
    LS_CHECK(find_text("MINI MAP",&x,&y));
    LS_CHECK(find_text("RTL-SDR ADS-B",&x,&y));
    LS_CHECK(find_text("LIST",&x,&y));
    LS_EQ_INT(escaped(pane),0);
    ls_scr_adsb.key(LS_TK_CHAR,'v');
    LS_CHECK(ls_scr_adsb.key(LS_TK_CHAR,'r'));
    LS_CHECK(ls_picker_active());
    ls_picker_close();
}

static uint32_t cursor_committed;
static bool cursor_tuner(ls_wf_owner_t owner,uint32_t hz)
{ (void)owner;cursor_committed=hz;return true; }
LS_CASE(fm_waterfall_arrows_select_space_commits)
{
    const tui_rect pane=PANES[1];
    fresh();FM.mode=FM_MODE_LISTEN;
    ls_scr_fm.enter();
    ls_wf_claim(LS_WF_OWNER_NONE,NULL);
    ls_wf_claim(LS_WF_OWNER_FM,"test");
    ls_wf_feed_t feed={.center_hz=100000000,.span_hz=240000,.live=true};
    float bins[64]={0};ls_wf_preview(LS_WF_OWNER_FM,bins,64,&feed);
    ls_wf_set_tuner(cursor_tuner);cursor_committed=0;

    /* Establish the spectrum plot and marker first, then prove that the VFO
       page's signal panel is not a hidden waterfall hit target. */
    ls_scr_fm.key(LS_TK_CHAR,'3');
    fresh();grid_for(pane);draw_pane(&ls_scr_fm,pane);
    ls_scr_fm.key(LS_TK_LEFT,0); /* normalize a stale/disabled marker */
    uint32_t start=ls_wf_marker_hz();LS_CHECK(start>0);
    ls_scr_fm.key(LS_TK_RIGHT,0);
    uint32_t moved=ls_wf_marker_hz();LS_CHECK(moved>start);
    LS_EQ_INT(cursor_committed,0);
    start=moved;
    const uint32_t tuned=FM.freq_hz;
    ls_scr_fm.key(LS_TK_CHAR,'1');
    fresh();grid_for(pane);draw_pane(&ls_scr_fm,pane);
    (void)ls_scr_fm.touch(pane.x+5,pane.y+9);
    LS_EQ_INT(ls_wf_marker_hz(),start);
    LS_EQ_INT(FM.freq_hz,tuned);

    /* On Spectrum, a tap in the plot selects its bin and Space commits it. */
    ls_scr_fm.key(LS_TK_CHAR,'3');
    fresh();grid_for(pane);draw_pane(&ls_scr_fm,pane);
    LS_CHECK(ls_scr_fm.touch(pane.x+3,pane.y+19));
    uint32_t selected=ls_wf_marker_hz();
    LS_CHECK(selected>0);LS_CHECK(selected!=start);LS_EQ_INT(cursor_committed,0);
    ls_scr_fm.key(LS_TK_CHAR,' ');
    LS_EQ_INT(cursor_committed,selected);
    ls_wf_set_tuner(NULL);ls_scr_fm.leave();
}

void rec_watch_sim_file_done(const char *result);
int rec_watch_sim_file_count(void);
int rec_watch_sim_file_dbm(void);
static void subghz_send_view(int n)
{
    ls_scr_subghz.enter();
    LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'5'));
    picker_choose("Send view",n);
    ls_opt_close();ls_picker_close();
    ls_scr_subghz.leave();
}
LS_CASE(record_fsk_raw_replay_uses_cc1101_power_and_requires_play)
{
    apps_once();rec_watch_enable(false);rec_watch_sim_file_done("");
    /* A file is sent at the power SUB-GHZ is set to: start at the lowest. */
    ls_scr_subghz.enter();read_page(&ls_scr_subghz);
    for(int i=0;i<SUBGHZ_TX_STEPS;i++)ls_scr_subghz.key(LS_TK_CHAR,'-');
    ls_scr_subghz.leave();
    subghz_file_t f; subghz_file_begin(&f);
    int32_t edges[6];
    const char *lines[]={"Filetype: Flipper SubGhz RAW File","Frequency: 433420000",
        "Preset: FuriHalSubGhzPreset2FSKDev476Async","Protocol: RAW",
        "RAW_Data: 417 -417 834 -417 417 -1251"};
    for(unsigned i=0;i<sizeof(lines)/sizeof(lines[0]);i++)
        subghz_file_line(&f,lines[i],edges,6);
    int before=rec_watch_sim_file_count();
    LS_CHECK(ls_scr_rec_replay_file("/sdcard/fsk.sub",&f,edges));
    LS_EQ_INT(rec_watch_sim_file_count(),before);
    const tui_rect panes[]={{1,2,46,63},{1,2,98,26}};
    int x,y;
    for(unsigned i=0;i<2;i++) {
        fresh();grid_for(panes[i]);draw_pane(&ls_scr_rec,panes[i]);
        LS_CHECK(find_text("TX RADIO  CC1101",&x,&y));
        LS_CHECK(find_text("[ 2-FSK ]",&x,&y));
        LS_CHECK(find_text("[ RAW ]",&x,&y));
        LS_EQ_INT(escaped(panes[i]),0);
    }
    ls_scr_rec.key(LS_TK_CHAR,'+');ls_scr_rec.key(LS_TK_CHAR,'+');
    ls_scr_rec.key(LS_TK_ENTER,0);
    LS_EQ_INT(rec_watch_sim_file_count(),before+1);
    LS_EQ_INT(rec_watch_sim_file_dbm(),5);
    rec_watch_sim_file_done("Sent FSK file once on CC1101");
    ls_scr_rec.key(LS_TK_TAB,0);ls_scr_rec.leave();
}
LS_CASE(record_replay_loads_without_tx_and_waits_for_real_completion)
{
    int64_t old_time=esp_timer_get_time();ls_shim_time_set(1000000);
    apps_once();rec_watch_enable(false);
    subghz_send_view(0);          /* TRACE: the pulses stay while it is sent */
    subghz_file_t f={.freq_hz=433920000,.filetype_ok=true,.edges=6,.edges_total=6,.span_us=1800};
    strcpy(f.protocol,"RAW");strcpy(f.preset,"FuriHalSubGhzPresetOok650Async");
    int32_t edges[]={300,-300,300,-300,300,-300};
    int before=rec_watch_sim_file_count();
    /* FILES opens a .sub straight in SUB-GHZ: REC, which used to host it,
       is gone. */
    LS_CHECK(ls_scr_rec_replay_file("/sdcard/test.sub",&f,edges));
    LS_EQ_INT(rec_watch_sim_file_count(),before);
    LS_EQ_INT(ls_tui_screen_current(),ls_tui_screen_index_of(&ls_scr_subghz));
    tui_rect pane={1,2,46,63};fresh();grid_for(pane);draw_pane(&ls_scr_subghz,pane);
    /* The file page: SUB-GHZ's keys over the player, whose own bar is gone. */
    int x,y;LS_CHECK(find_text("SEND",&x,&y));LS_CHECK(!find_text("PLAY ONCE",&x,&y));
    if (find_text("MHz",&x,&y)) {
        enum { DIGIT_W=42, DIGIT_H=5 };
        tui_cell digit_cells[DIGIT_W*DIGIT_H];
        tui_surface digits={.w=DIGIT_W,.h=DIGIT_H,.back=digit_cells};
        ls_dui_vfd(&digits,tui_rect_make(0,0,DIGIT_W,DIGIT_H),"433.920 MHz",LS_DUI_VFD_CYAN|LS_DUI_VFD_BARE);
        bool matches=true;
        for(int row=0;row<DIGIT_H;row++)for(int col=0;col<DIGIT_W;col++) {
            const tui_cell expected=digit_cells[row*DIGIT_W+col];
            if(expected.ch==' ')continue;
            const tui_cell actual=g_back[(y-DIGIT_H+1+row)*W+pane.x+2+col];
            matches=matches && actual.ch==expected.ch && actual.attr==expected.attr;
        }
        LS_CHECK_MSG(matches,"replay frequency segments do not read 433.920 MHz");
    } else LS_CHECK_MSG(false,"replay frequency has no MHz readout");
    LS_CHECK(find_text("PULSE TRACE",&x,&y));
    const int trace_row=y+3;
    tui_cell before_trace[3*W];
    memcpy(before_trace,&g_back[trace_row*W],sizeof(before_trace));
    ls_scr_subghz.key(LS_TK_CHAR,'+');ls_scr_subghz.key(LS_TK_ENTER,0);
    LS_EQ_INT(rec_watch_sim_file_count(),before+1);LS_EQ_INT(rec_watch_sim_file_dbm(),0);
    ls_scr_subghz.key(LS_TK_ENTER,0);LS_EQ_INT(rec_watch_sim_file_count(),before+1);
    LS_CHECK(!ls_scr_rec_replay_file("/sdcard/other.sub",&f,edges));
    fresh();draw_pane(&ls_scr_subghz,pane);LS_CHECK(find_text("BUSY",&x,&y));
    LS_CHECK(find_text("PULSE TRACE",&x,&y));
    LS_CHECK(!memcmp(before_trace,&g_back[trace_row*W],sizeof(before_trace)));
    ls_shim_time_advance(175000);
    fresh();draw_pane(&ls_scr_subghz,pane);
    LS_CHECK(!memcmp(before_trace,&g_back[trace_row*W],sizeof(before_trace)));
    LS_CHECK(find_text("#1 ON 300 us",&x,&y));
    rec_watch_sim_file_done("Sent file once on CC1101");
    fresh();draw_pane(&ls_scr_subghz,pane);LS_CHECK(find_text("Sent file once",&x,&y));
    LS_CHECK(!memcmp(before_trace,&g_back[trace_row*W],sizeof(before_trace)));
    ls_shim_time_advance(300000);fresh();draw_pane(&ls_scr_subghz,pane);
    LS_CHECK(!memcmp(before_trace,&g_back[trace_row*W],sizeof(before_trace)));
    LS_CHECK(find_text("PULSE TRACE",&x,&y));
    bool high=false,low=false;
    for(int i=pane.x+3;i<pane.x+pane.w-3;i++) {
        const tui_cell mark=g_back[trace_row*W+i],space=g_back[(trace_row+2)*W+i];
        if(mark.ch=='-') {
            uint8_t fg=mark.attr&15;
            LS_CHECK(fg==(TUI_GREEN|TUI_BRIGHT) || fg==(TUI_YELLOW|TUI_BRIGHT));
            if(fg==(TUI_GREEN|TUI_BRIGHT))high=true;
        }
        if(space.ch=='-' && (space.attr&15)==(TUI_CYAN|TUI_BRIGHT))low=true;
    }
    LS_CHECK(high && low);
    f.invalid=true;LS_CHECK(!ls_scr_rec_replay_file("/sdcard/bad.sub",&f,edges));
    ls_scr_subghz.key(LS_TK_TAB,0);ls_scr_subghz.leave();subghz_send_view(1);ls_shim_time_set(old_time);
}

/* ---- UPDATE ---------------------------------------------------------------- */

static long s_ota_stage, s_ota_got, s_ota_trial = 12;
static int  s_ota_steps;
static const char *s_ota_failed = "";
static bool fake_ota_stage(ls_val_t *o)   { o->kind = LS_VAL_INT; o->i = s_ota_stage; return true; }
static bool fake_ota_got(ls_val_t *o)     { o->kind = LS_VAL_INT; o->i = s_ota_got; return true; }
static bool fake_ota_size(ls_val_t *o)    { o->kind = LS_VAL_INT; o->i = 3787600; return true; }
static bool fake_ota_trial(ls_val_t *o)   { o->kind = LS_VAL_INT; o->i = s_ota_stage == 9 ? s_ota_trial : 0; return true; }
static bool fake_ota_build(ls_val_t *o)   { o->kind = LS_VAL_TEXT; o->s = "2.8.4-rc1-g47096733100f"; return true; }
static bool fake_ota_running(ls_val_t *o) { o->kind = LS_VAL_TEXT; o->s = "2.8.3-gf6007a1684f0"; return true; }
static bool fake_ota_failed(ls_val_t *o)  { o->kind = LS_VAL_TEXT; o->s = s_ota_failed; return true; }
static bool fake_ota_state(ls_val_t *o)   { o->kind = LS_VAL_TEXT; o->s = "the state line"; return true; }
static ls_act_status_t fake_ota_step(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    (void)out;
    s_ota_steps++;
    return LS_ACT_OK;
}

static int  s_ota_parks, s_ota_keeps;
static bool fake_ota_guest(ls_val_t *o)   { o->kind = LS_VAL_TEXT; o->s = "HALF-LIFE"; return true; }
static bool fake_ota_saved(ls_val_t *o)   { o->kind = LS_VAL_INT; o->i = 40; return true; }
static ls_act_status_t fake_ota_park(const ls_args_t *in, ls_val_t *out)
{
    (void)out;
    if (in->v[0].i) s_ota_parks++;
    else s_ota_keeps++;
    return LS_ACT_OK;
}

static void fake_ota_publish(void)
{
    ls_value_publish("ota.guest", NULL, fake_ota_guest);
    ls_value_publish("ota.saved", "%", fake_ota_saved);
    ls_action_register("ota.park", "i", LS_CAP_STORE | LS_CAP_POWER, fake_ota_park, "test");
    ls_value_publish("ota.stage", NULL, fake_ota_stage);
    ls_value_publish("ota.got", "B", fake_ota_got);
    ls_value_publish("ota.size", "B", fake_ota_size);
    ls_value_publish("ota.trial", "s", fake_ota_trial);
    ls_value_publish("ota.build", NULL, fake_ota_build);
    ls_value_publish("ota.running", NULL, fake_ota_running);
    ls_value_publish("ota.failed", NULL, fake_ota_failed);
    ls_value_publish("ota.state", NULL, fake_ota_state);
    ls_action_register("ota.step", "", LS_CAP_STORE | LS_CAP_POWER, fake_ota_step, "test");
}

/* The first cell of a figure from the top of `pane`: on the update page that
   is the big word, which nothing above it draws in. */
static bool first_figure(tui_rect pane, int *col, int *row)
{
    for (int y = pane.y; y < pane.y + pane.h; y++)
        for (int x = pane.x; x < pane.x + pane.w; x++)
            if (g_back[y * W + x].ch == LS_TUI_SHADE_FULL) { *col = x; *row = y; return true; }
    return false;
}

LS_CASE(the_update_app_draws_every_stage_inside_its_pane_and_its_button_installs)
{
    fake_ota_publish();
    const int64_t old_time = esp_timer_get_time();

    for (unsigned p = 0; p < 4; p++) {
        const tui_rect pane = PANES[p];
        s_ota_stage = 0;
        s_ota_failed = "";
        const int asked = s_ota_steps;
        ls_scr_update.enter();
        LS_EQ_INT(s_ota_steps, asked + 1);               /* opening the app checks */

        int c, r;
        for (long st = 0; st <= 9; st++) {
            s_ota_stage = st;
            s_ota_got = st == 5 ? 2400000 : st == 8 ? 900000 : 0;
            /* several moments: every effect has to stay inside at any time */
            for (int f = 0; f < 4; f++) {
                ls_shim_time_set(7000000 + (int64_t)f * 377000 + st * 1000003);
                fresh();
                draw_pane(&ls_scr_update, pane);
                LS_CHECK_MSG(escaped(pane) == 0, "stage %ld frame %d drew outside a %dx%d pane",
                             st, f, pane.w, pane.h);
            }
            LS_CHECK_MSG(find_text("SYSTEM UPDATE", &c, &r), "stage %ld has no panel on a %dx%d pane",
                         st, pane.w, pane.h);
        }

        /* READY: the big button says what it installs, and a tap on it
           installs; so does ENTER */
        s_ota_stage = 4;
        s_ota_got = 0;
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK_MSG(find_text("2.8.4-rc1  3.6 MB", &c, &r), "no INSTALL button on a %dx%d pane",
                     pane.w, pane.h);
        int before = s_ota_steps;
        LS_CHECK(ls_scr_update.touch(c, r));
        LS_EQ_INT(s_ota_steps, before + 1);
        before = s_ota_steps;
        LS_CHECK(ls_scr_update.key(LS_TK_ENTER, 0));
        LS_EQ_INT(s_ota_steps, before + 1);

        /* and so does READY itself, where there is room for the word */
        const bool word = pane.h >= 55 || (pane.w >= 92 && pane.h >= 22);
        if (word) {
            LS_CHECK_MSG(first_figure(pane, &c, &r), "no READY on a %dx%d pane", pane.w, pane.h);
            before = s_ota_steps;
            LS_CHECK(ls_scr_update.touch(c, r));
            LS_EQ_INT(s_ota_steps, before + 1);
        }

        /* a build that did not start last time is offered again, said so */
        s_ota_failed = "2.8.4-rc1-g47096733100f";
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK_MSG(find_text("2.8.4-rc1 again", &c, &r), "no retry button on a %dx%d pane",
                     pane.w, pane.h);
        LS_CHECK_MSG(find_text("did not start", &c, &r), "no rollback line on a %dx%d pane",
                     pane.w, pane.h);
        s_ota_failed = "";

        /* the latest already: CHECK asks again */
        s_ota_stage = 3;
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK_MSG(find_text("ask the server again", &c, &r), "no CHECK button on a %dx%d pane",
                     pane.w, pane.h);
        before = s_ota_steps;
        LS_CHECK(ls_scr_update.touch(c, r));
        LS_EQ_INT(s_ota_steps, before + 1);

        /* mid-download, and while a new build is on trial, nothing is
           pressable: no button, and ENTER does nothing */
        for (long st = 5; st <= 9; st += 4) {
            s_ota_stage = st;
            fresh();
            draw_pane(&ls_scr_update, pane);
            LS_CHECK_MSG(!find_text("ask the server again", &c, &r), "stage %ld has a button on a %dx%d pane",
                         st, pane.w, pane.h);
            before = s_ota_steps;
            LS_CHECK(ls_scr_update.key(LS_TK_ENTER, 0));
            LS_EQ_INT(s_ota_steps, before);
        }

        LS_CHECK(!ls_scr_update.key(LS_TK_ESC, 0));      /* ESC is the router's: HOME */
    }
    ls_shim_time_set(old_time);
    s_ota_stage = 0;
}

/* An app in the slot the update needs: the page asks, and only a press on one
   of the two answers counts. */
LS_CASE(update_asks_before_parking_the_app_in_the_slot)
{
    fake_ota_publish();
    const int64_t old_time = esp_timer_get_time();
    const bool old_card = ls_test_sd_mounted;
    for (unsigned p = 0; p < 4; p++) {
        const tui_rect pane = PANES[p];
        int c, r, pc, pr;
        ls_shim_time_set(20000000);
        ls_test_sd_mounted = true;
        s_ota_stage = LS_OTA_ST_ASK;
        s_ota_got = 0;
        const int steps = s_ota_steps;
        int parks = s_ota_parks, keeps = s_ota_keeps;

        ls_scr_update.enter();                           /* opening the page answers nothing */
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK_MSG(escaped(pane) == 0, "the question left a %dx%d pane", pane.w, pane.h);
        LS_CHECK_MSG(find_text("then install", &pc, &pr), "no PARK on a %dx%d pane", pane.w, pane.h);

        /* the second tap of a double tap on INSTALL */
        LS_CHECK(ls_scr_update.touch(pc, pr));
        LS_CHECK(ls_scr_update.key(LS_TK_ENTER, 0));
        LS_CHECK(ls_scr_update.key(LS_TK_ESC, 0));
        LS_EQ_INT(s_ota_parks, parks);
        LS_EQ_INT(s_ota_keeps, keeps);

        ls_shim_time_advance(700000);
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK(ls_scr_update.touch(pc, pr));
        LS_EQ_INT(s_ota_parks, ++parks);
        LS_CHECK(ls_scr_update.key(LS_TK_ENTER, 0));
        LS_EQ_INT(s_ota_parks, ++parks);

        /* KEEP: the button on the page, the one in the bar, N and ESC */
        const bool page = find_text("no update", &c, &r);
        LS_CHECK_MSG(page, "no KEEP on a %dx%d pane", pane.w, pane.h);
        LS_CHECK(ls_scr_update.touch(c, r));
        LS_EQ_INT(s_ota_keeps, ++keeps);
        LS_CHECK(ls_scr_update.key(LS_TK_CHAR, 'n'));
        LS_EQ_INT(s_ota_keeps, ++keeps);
        LS_CHECK(ls_scr_update.key(LS_TK_ESC, 0));
        LS_EQ_INT(s_ota_keeps, ++keeps);

        /* no card: PARK says so and does nothing, KEEP still works */
        ls_test_sd_mounted = false;
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK(find_text("no SD card", &c, &r));
        LS_CHECK(ls_scr_update.touch(pc, pr));
        LS_CHECK(ls_scr_update.key(LS_TK_ENTER, 0));
        LS_EQ_INT(s_ota_parks, parks);
        LS_CHECK(ls_scr_update.key(LS_TK_ESC, 0));
        LS_EQ_INT(s_ota_keeps, ++keeps);
        ls_test_sd_mounted = true;

        /* saving: nothing to press */
        s_ota_stage = LS_OTA_ST_PARKING;
        fresh();
        draw_pane(&ls_scr_update, pane);
        LS_CHECK_MSG(escaped(pane) == 0, "the save left a %dx%d pane", pane.w, pane.h);
        LS_CHECK(!find_text("then install", &c, &r));
        LS_CHECK(ls_scr_update.key(LS_TK_ENTER, 0));
        LS_EQ_INT(s_ota_parks, parks);
        LS_EQ_INT(s_ota_steps, steps);
    }
    ls_test_sd_mounted = old_card;
    ls_shim_time_set(old_time);
    s_ota_stage = 0;
}

LS_CASE(update_transfer_motion_stops_without_received_bytes)
{
    fake_ota_publish();
    const int64_t old_time = esp_timer_get_time();
    static tui_cell before[W * H];
    s_ota_stage = 5;
    s_ota_got = 100000;
    for (int p = 1; p <= 2; p++) {
        ls_shim_time_set(9000000);
        ls_scr_update.enter();
        fresh(); draw_pane(&ls_scr_update, PANES[p]);
        memcpy(before, g_back, sizeof(before));
        ls_shim_time_advance(100000);
        fresh(); draw_pane(&ls_scr_update, PANES[p]);
        LS_CHECK(!memcmp(before, g_back, sizeof(before)));
        s_ota_got += 4096;
        fresh(); draw_pane(&ls_scr_update, PANES[p]);
        LS_CHECK(memcmp(before, g_back, sizeof(before)) != 0);
        ls_shim_time_advance(3000000);
        fresh(); draw_pane(&ls_scr_update, PANES[p]);
        int c, r;
        LS_CHECK(find_text("waiting for update data", &c, &r));
    }
    ls_shim_time_set(old_time);
    s_ota_stage = 0;
}

LS_CASE(update_idle_available_and_success_effects_stay_still)
{
    fake_ota_publish();
    const int64_t old_time = esp_timer_get_time();
    static tui_cell before[W * H];
    const long stages[] = { 0, 3, 4, 9, 10 };
    for (int p = 1; p <= 2; p++) {
        for (unsigned i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
            s_ota_stage = stages[i];
            ls_shim_time_set(9000000);
            fresh(); draw_pane(&ls_scr_update, PANES[p]);
            ls_shim_time_advance(300000);
            fresh(); draw_pane(&ls_scr_update, PANES[p]);
            memcpy(before, g_back, sizeof(before));
            ls_shim_time_advance(3000000);
            fresh(); draw_pane(&ls_scr_update, PANES[p]);
            LS_CHECK(!memcmp(before, g_back, sizeof(before)));
        }
    }
    ls_shim_time_set(old_time);
    s_ota_stage = 0;
}

LS_CASE(update_pending_or_failed_validation_blocks_keys_and_touch)
{
    fake_ota_publish();
    s_ota_stage = 9;
    for (long trial = -2; trial <= -1; trial++) {
        s_ota_trial = trial;
        for (int p = 1; p <= 2; p++) {
            fresh(); draw_pane(&ls_scr_update, PANES[p]);
            int c, r;
            LS_CHECK(!find_text("kept", &c, &r));
            LS_CHECK(find_text(trial == -2 ? "validation failed" : "waiting for health", &c, &r));
            int before = s_ota_steps;
            ls_scr_update.key(LS_TK_ENTER, 0);
            LS_EQ_INT(s_ota_steps, before);
            LS_CHECK(find_text("WAIT", &c, &r));
            ls_scr_update.touch(c, r);
            LS_EQ_INT(s_ota_steps, before);
        }
    }
    s_ota_trial = 12;
    s_ota_stage = 0;
}

LS_CASE(update_is_an_app_that_settings_opens_and_the_shell_takes_home)
{
    fake_ota_publish();
    apps_once();
    s_ota_stage = 3;
    settings_open("NETWORK", PANES[1]);
    int c, r;
    LS_CHECK_MSG(find_text("Update", &c, &r), "no Update box in NETWORK");
    LS_CHECK(ls_scr_settings.touch(c, r));
    LS_EQ_INT(ls_tui_screen_current(), ls_tui_screen_index_of(&ls_scr_update));
    ls_anim_cancel();

    fresh();
    draw_pane(&ls_scr_update, PANES[1]);
    LS_CHECK_MSG(!find_text("BACK", &c, &r), "the shell has the way home, not the page");
    LS_CHECK(!ls_scr_update.key(LS_TK_ESC, 0));
    ls_scr_settings.enter();
    s_ota_stage = 0;
}

extern const char *ls_test_radio_claimed;

LS_CASE(falls_p25_lr2021_names_the_radio_and_explains_missing_spectrum)
{
    P25.lr_iq_active = false;
    ls_rsel_hw_t hw = {0};
    hw.present[LS_RSEL_LORA] = true;
    hw.lora_lr20xx = true;
    hw.lora_name = "LR2021";
    hw.lora_caps = LS_LORA_CAP_FSK | LS_LORA_CAP_FSK_STREAM;
    lssim_rsel_board(&hw);
    ls_rsel_set(LS_RSEL_P25, LS_RSEL_LORA);
    ls_rsel_set(LS_RSEL_WATERFALL, LS_RSEL_SDR_RTL);
    ls_test_radio_claimed = "P25";
    ls_scr_falls.enter();
    ls_wf_source_select(LS_WF_SRC_AUTO);      /* P25 has the chip: FALLS cannot take it for itself */
    /* MODE selects P25 through the screen's own start and flash path. */
    ls_scr_falls.key(LS_TK_CHAR, 'e');
    ls_picker_select(6);
    ls_picker_key(LS_TK_ENTER, 0);
    int x, y;
    for (int pane = 0; pane < 4; pane++) {
        fresh();
        draw_pane(&ls_scr_falls, PANES[pane]);
        LS_CHECK(find_text("LR2021", &x, &y));
        LS_CHECK(find_text("I/Q acquiring", &x, &y));
        LS_CHECK(!find_text("LR FSK: no IQ", &x, &y));
        LS_CHECK(!find_text("select LR IQ", &x, &y));
        LS_CHECK(!find_text("no receiver is producing a spectrum", &x, &y));
        LS_CHECK(!find_text("RTL-SDR", &x, &y));
        LS_EQ_INT(LS_RSEL_LORA, ls_rsel_effective(LS_RSEL_WATERFALL));
        LS_EQ_INT(0, escaped(PANES[pane]));
        P25.lr_iq_active = true;
        fresh();
        draw_pane(&ls_scr_falls, PANES[pane]);
        LS_CHECK(!find_text("I/Q acquiring", &x, &y));
        LS_CHECK(!find_text("LR2021 gives no P25 spectrum", &x, &y));
        P25.lr_iq_active = false;
    }
    ls_scr_falls.leave();
    ls_test_radio_claimed = NULL;
    board_usual();
}

LS_CASE(aprs_station_list_detail_and_touch_fit_portrait_and_landscape)
{
    ls_shim_time_set(120000000); aprs_store_clear();
    aprs_packet_t p;
    LS_CHECK(aprs_parse("N3STAT", "APRS", (const uint8_t *)">ready", 6, &p));
    aprs_store_receive(&p, NULL);
    const char *info = "!4903.50N/07201.75W_180/010g020t072h50b10132";
    LS_CHECK(aprs_parse("WX0XYZ", "APRS", (const uint8_t *)info, strlen(info), &p));
    aprs_store_receive(&p, NULL);
    for (int pane = 0; pane < 2; ++pane) {
        FM.mode = FM_MODE_APRS; ls_scr_fm.enter();
        fresh(); draw_pane(&ls_scr_fm, PANES[pane]);
        int x, y;
        LS_CHECK(find_text("STATIONS", &x, &y));
        LS_CHECK(find_text(" HEARD ", &x, &y));      /* the badge while one just came in */
        LS_CHECK(find_text("WX0XYZ", &x, &y));
        LS_EQ_INT(0, escaped(PANES[pane]));
        LS_CHECK(ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[pane]);
        LS_CHECK(find_text("WEATHER", &x, &y));
        LS_CHECK(find_text("50%", &x, &y));          /* the temperature is in large figures */
        LS_EQ_INT(0, escaped(PANES[pane]));
        LS_CHECK(ls_scr_fm.key(LS_TK_DOWN, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[pane]);
        LS_CHECK(find_text("STATUS", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_UP, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[pane]);
        LS_CHECK(find_text("WEATHER", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
        fresh(); draw_pane(&ls_scr_fm, PANES[pane]);
        LS_CHECK(find_text("HEARD  2", &x, &y));
        ls_scr_fm.leave();
    }
    ls_shim_time_advance(3000000);
    FM.mode = FM_MODE_APRS; ls_scr_fm.enter();
    fresh(); draw_pane(&ls_scr_fm, PANES[1]);
    int x, y; LS_CHECK(find_text("HEARD  2", &x, &y)); LS_CHECK(!find_text(" HEARD ", &x, &y));
    ls_scr_fm.leave(); aprs_store_clear();
}

LS_CASE(aprs_layered_options_step_presets_limits_and_honour_frequency_lock)
{
    fresh(); board_usual(); ls_opt_close();
    aprs_options_t saved, o; aprs_options_get(&saved);
    o = saved; o.preset = 0; o.keep_minutes = 30; o.max_km = 0; aprs_options_set(&o);
    FM.mode = FM_MODE_APRS; FM.freq_hz = 144390000; lakeshark_fm_frequency_lock(false);
    ls_opt_open(&fm_aprs_options); picker_find("KEEP FOR");
    LS_CHECK(ls_picker_key(LS_TK_RIGHT, 0)); aprs_options_get(&o); LS_EQ_INT(35, o.keep_minutes);
    LS_CHECK(ls_picker_key(LS_TK_LEFT, 0)); aprs_options_get(&o); LS_EQ_INT(30, o.keep_minutes);
    picker_find("MAX DISTANCE"); LS_CHECK(ls_picker_key(LS_TK_RIGHT, 0));
    aprs_options_get(&o); LS_EQ_INT(16, o.max_km);    /* one step is 10 miles */
    picker_find("FREQUENCY"); LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    picker_find("PRESET");
    LS_CHECK(ls_picker_key(LS_TK_RIGHT, 0)); aprs_options_get(&o);
    LS_EQ_INT(1, o.preset); LS_EQ_INT(144800000, FM.freq_hz);
    lakeshark_fm_frequency_lock(true);
    LS_CHECK(ls_picker_key(LS_TK_LEFT, 0)); aprs_options_get(&o);
    LS_EQ_INT(1, o.preset); LS_EQ_INT(144800000, FM.freq_hz);
    lakeshark_fm_frequency_lock(false);
    LS_CHECK(ls_picker_key(LS_TK_LEFT, 0)); aprs_options_get(&o);
    LS_EQ_INT(0, o.preset); LS_EQ_INT(144390000, FM.freq_hz);
    ls_opt_close(); aprs_options_set(&saved);
}

LS_CASE(fm_tone_readout_and_layered_arrow_controls)
{
    fresh(); board_usual(); ls_opt_close(); scan_engine_stop();
    ls_action_register("fm.submode", "s", LS_CAP_TUNE, fm_test_select, "FM mode");
    FM.mode=FM_MODE_LISTEN; FM.freq_hz=154785000;
    FM.tone_show=true; FM.tone_required=13;
    FM.tone_detected=(fm_tone_result_t){13,0.95f};
    for (int i=0;i<2;++i) {
        fm_page_drawn(FM_MODE_LISTEN,0,PANES[i]);
        int x,y;
        LS_CHECK(find_text("TONE",&x,&y));
        LS_CHECK(find_text("100.0 Hz",&x,&y));
    }
    const tui_rect pane={1,2,46,63};
    grid_for(pane); fresh(); ls_scr_fm.draw(&g_sf,pane);
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR,'o'));
    picker_find("TONE"); LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    fresh(); ls_picker_draw(&g_sf,pane);
    int x,y;
    LS_CHECK(find_text("NFM > TONE",&x,&y));
    LS_CHECK(find_text("TONE SQUELCH",&x,&y));
    LS_CHECK(ls_picker_key(LS_TK_RIGHT,0)); LS_EQ_INT(FM.tone_required,14);
    LS_CHECK(ls_picker_key(LS_TK_LEFT,0)); LS_EQ_INT(FM.tone_required,13);
    picker_find("DETECTED"); LS_CHECK(ls_picker_key(LS_TK_ENTER,0));
    LS_CHECK(!FM.tone_show);
    ls_opt_close();
    fm_page_drawn(FM_MODE_LISTEN,0,pane);
    LS_CHECK(!find_text("100.0 Hz",&x,&y));
    FM.tone_required=0; FM.tone_detected=(fm_tone_result_t){0};
    ls_scr_fm.leave();
}

LS_CASE(adsb_detail_labels_unknown_zero_stale_trust_and_signal)
{
    apps_once();
    ls_shim_time_set(30000000);
    adsb_state_init();
    adsb_aircraft_t *a = adsb_state_find_or_create(0x123456);
    a->last_seen_us = esp_timer_get_time();
    a->altitude_valid = true;
    a->altitude_ts_us = 1000000;
    a->vert_rate_valid = true;
    a->vert_rate_ts_us = esp_timer_get_time();
    a->pos_valid = true;
    a->pos_ts_us = 1000000;
    adsb_select_set_icao(a->icao);
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    LS_CHECK(ls_scr_adsb.key(LS_TK_ENTER, 0));
    fresh();
    draw_pane(&ls_scr_adsb, PANES[0]);
    int x, y;
    LS_CHECK(find_text("0 ft stale", &x, &y));
    LS_CHECK(find_text("0 ft/min", &x, &y));
    LS_CHECK(find_text("unknown", &x, &y));
    LS_CHECK(find_text("29s stale", &x, &y));
    LS_CHECK(find_text("TRUST", &x, &y));
    LS_CHECK(find_text("SIGNAL", &x, &y));
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}

LS_CASE(adsb_traffic_keeps_newest_on_right_between_its_two_figures)
{
    apps_once();
    adsb_state_init();
    if (ls_scr_adsb.enter) ls_scr_adsb.enter();
    s_adsb_rising_history = true;
    fresh();
    const tui_rect pane = {1, 2, 70, 18};
    draw_pane(&ls_scr_adsb, pane);
    int x, y, rx = 0, ry = 0;
    LS_CHECK(find_text("msg/s", &rx, &ry));
    /* "heard" is also in the empty list's words, so look on the strip's row. */
    y = ry;
    for (x = pane.x; x < rx && (g_back[y * W + x].ch != 'h' || g_back[y * W + x + 4].ch != 'd'); ++x) { }
    LS_CHECK_MSG(x < rx, "no count of aircraft heard on the strip's row");
    int first = -1, last = -1, dots[2] = {0, 0};
    for (int col = x + 5; col < rx; ++col) {
        const int ch = g_back[y * W + col].ch;
        if (ch < 0x2800 || ch > 0x28ff) continue;
        if (first < 0) first = col;
        last = col;
    }
    LS_CHECK(first > 0 && last > first + 20);
    for (int k = 0; k < 2 && first > 0; ++k)
        for (int bits = g_back[y * W + (k ? last : first)].ch & 0xff; bits; bits >>= 1) dots[k] += bits & 1;
    LS_EQ_INT(1, dots[0]);                          /* the floor where nothing came in */
    LS_CHECK_MSG(dots[1] >= 7, "the newest second has %d dots", dots[1]);
    s_adsb_rising_history = false;
    if (ls_scr_adsb.leave) ls_scr_adsb.leave();
}


LS_CASE(fm_pages_outlive_the_receivers_ring_and_a_lost_place_goes_to_the_newest)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        seed_fm(); FM.mode = FM_MODE_POCSAG;
        fm_pages_seed(FM_PAGE_LOG_MAX);
        ls_scr_fm.enter();
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        fm_page_arrives(999);                   /* msg-100 left the receiver's ring */
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        for (int i = 0; i < FM_PAGE_LOG_MAX; ++i) ls_scr_fm.key(LS_TK_DOWN, 0);
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        int x, y;
        LS_CHECK(find_text("msg-100", &x, &y));
        LS_CHECK(find_text("newer above", &x, &y));
        /* So many since that the log let it go as well. */
        for (int i = 0; i < LS_PAGER_MAX; ++i) {
            fm_page_arrives(2000 + i);
            fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        }
        char last[16]; snprintf(last, sizeof(last), "msg-%d", 2000 + LS_PAGER_MAX - 1);
        LS_CHECK(!find_text("msg-100", &x, &y));
        LS_CHECK(!find_text("newer above", &x, &y));
        LS_CHECK(find_text(last, &x, &y));
        ls_scr_fm.leave();
    }
}

LS_CASE(fm_acars_messages_counters_detail_and_eviction)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        acars_app_clear();
        acars_app_inject("N123ABC", "H1", "FIRST message has a long retained body that should wrap across several rows and remain accessible through the message detail. It exceeds the pager text cap and must retain all of its final words: END OF MESSAGE.");
        acars_state_t *state = acars_app_state_mut();
        state->n_synced = 12; state->n_bad_crc = 3;
        FM.mode = FM_MODE_ACARS; ls_scr_fm.enter();
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        int x, y;
        LS_CHECK(find_text("MESSAGES", &x, &y));
        LS_CHECK(find_text("DELIVERED 1", &x, &y));
        LS_CHECK(find_text("BAD CRC 3", &x, &y));
        LS_CHECK(find_text("SYNC 12", &x, &y));
        LS_CHECK(find_text("OPEN 1/1", &x, &y));
        LS_CHECK(ls_scr_fm.touch(x, y));
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("FIRST message", &x, &y));
        LS_CHECK(find_text("MESSAGE.", &x, &y));
        for (int i = 0; i < ACARS_MSG_LOG_MAX; ++i) {
            acars_app_inject("N999ABC", "Q0", "replacement");
            state->msgs[(state->msg_head + ACARS_MSG_LOG_MAX - 1) % ACARS_MSG_LOG_MAX].ts_us += i + 1;
        }
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("that message is gone", &x, &y));
        LS_CHECK(ls_scr_fm.key(LS_TK_ESC, 0));
        LS_CHECK(!ls_scr_fm.key(LS_TK_ESC, 0));
        ls_scr_fm.leave();
    }
    acars_app_clear();
}

/* An alert outlasts its message. NNNN ends what the station reads out; the
   page goes on until the header's time is up. */
LS_CASE(fm_same_alert_outlasts_its_message)
{
    same_options_t all = { .include_tests = true };
    same_options_set(&all);
    for (int orientation = 0; orientation < 2; ++orientation) {
        static same_alert_t a;
        char head[80], when[8];
        const time_t at = time(NULL);
        strftime(when, sizeof(when), "%j%H%M", gmtime(&at));
        snprintf(head, sizeof(head), "ZCZC-WXR-TOR-020901+0030-%s-TEST/NWS-", when);
        LS_CHECK(same_parse(head, &a));
        same_store_receive(&a, NULL);
        a.ended = true; same_store_receive(&a, NULL);
        FM.mode = FM_MODE_SAME; ls_scr_fm.enter();
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        int x, y;
        /* The minute the header was cut in may be nearly over. */
        LS_CHECK(find_text("0:30 left", &x, &y) || find_text("0:29 left", &x, &y));
        LS_CHECK((g_back[y * W + x].attr & 7) == TUI_RED);
        LS_CHECK(!find_text("ended", &x, &y) && (orientation || !find_text("expired", &x, &y)));
        /* A second one for the same place, twenty minutes later. */
        ls_shim_time_advance(20 * 60000000LL);
        snprintf(head, sizeof(head), "ZCZC-WXR-SVR-020901+0100-%s-TEST/NWS-", when);
        LS_CHECK(same_parse(head, &a));
        same_store_receive(&a, NULL);
        /* The host's own clock stands: twenty minutes behind the header now,
           which is a clock that is wrong, so both count from when they came. */
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("0:10 left", &x, &y) && (find_text("1:00 left", &x, &y) || find_text("0:59 left", &x, &y)));
        /* The first runs out with the page open. */
        ls_shim_time_advance(12 * 60000000LL);
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(find_text("expired", &x, &y) && find_text("0:48 left", &x, &y));
        LS_CHECK(find_text("TOR", &x, &y) && find_text("SVR", &x, &y));
        ls_shim_time_advance(3600 * 1000000LL);
        fresh(); draw_pane(&ls_scr_fm, PANES[orientation]);
        LS_CHECK(!find_text(" left", &x, &y));
        ls_scr_fm.leave();
    }
}

LS_CASE(fm_vfo_reports_receiver_loss_stall_and_failed_tune)
{
    seed_fm(); FM.mode = FM_MODE_LISTEN; FM.noise = 0; FM.squelch_open = true;
    const ls_radio_err_t errors[] = {LS_RADIO_ERR_DISCONNECTED, LS_RADIO_ERR_TIMEOUT, LS_RADIO_ERR_BUSY};
    const char *labels[] = {"OFFLINE", "STALLED", "WAITING"};
    for (int i = 0; i < 3; ++i) {
        s_fm_receiver.receiver_streaming = false;
        s_fm_receiver.receiver_error = errors[i];
        fm_page_drawn(FM_MODE_LISTEN, 0, PANES[1]);
        int x, y;
        LS_CHECK(find_text(labels[i], &x, &y));
        LS_EQ_INT(count_char('^'), 0);
    }
    s_fm_receiver.receiver_streaming = true;
    s_fm_receiver.tune_state = LS_IQ_RESULT_FAILED;
    fm_page_drawn(FM_MODE_LISTEN, 0, PANES[1]);
    int x, y;
    LS_CHECK(find_text("TUNE FAILED", &x, &y));
    LS_EQ_INT(count_char('^'), 0);
    s_fm_receiver = (ls_iq_control_status_t){.receiver_streaming=true, .tune_state=LS_IQ_RESULT_EFFECTIVE};
    ls_scr_fm.leave();
}

LS_CASE(fm_mute_touch_and_key_preserve_volume_and_reentry)
{
    for (int orientation = 0; orientation < 2; ++orientation) {
        s_audio_muted = false; s_audio_vol = 37;
        fm_page_drawn(FM_MODE_LISTEN, 0, PANES[orientation]);
        int x, y;
        LS_CHECK(find_text("MUTE", &x, &y));
        LS_CHECK(ls_scr_fm.touch(x, y));
        LS_CHECK(s_audio_muted); LS_EQ_INT(s_audio_vol, 37);
        ls_scr_fm.leave(); ls_scr_fm.enter();
        LS_CHECK(s_audio_muted);
        LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'b'));
        LS_CHECK(!s_audio_muted); LS_EQ_INT(s_audio_vol, 37);
        ls_scr_fm.leave();
    }
    s_audio_vol = 60;
}


LS_CASE(fm_chip_auto_searches_both_rates_and_polarities_and_holds_pages)
{
    lssim_rsel_m5 = true;    /* the SX1262 without I/Q, on its FSK route */
    board_usual(); ls_rsel_set(LS_RSEL_PAGER, LS_RSEL_LORA);
    ls_shim_time_set(1000000);
    lssim_field_pager(0, 0);
    FM.mode = FM_MODE_POCSAG; FM.freq_hz = 152600000;
    FM.pocsag_auto = true; FM.pocsag_lock_baud = 2400;
    ls_scr_fm.enter();
    ls_field_state_t state;
    for (int i = 0; i < 4; ++i) {
        fresh(); draw_pane(&ls_scr_fm, PANES[0]);
        ls_field_snapshot(&state);
        LS_EQ_INT(state.fsk.bitrate, i % 2 ? 2400 : 1200);
        LS_EQ_INT(state.config.invert_iq, i >= 2);
        ls_shim_time_set(1000000 + (i + 1) * 5000000LL);
    }
    lssim_field_pager(1, 1);
    fresh(); draw_pane(&ls_scr_fm, PANES[0]);
    ls_shim_time_set(30000000);
    fresh(); draw_pane(&ls_scr_fm, PANES[0]);
    ls_field_state_t held; ls_field_snapshot(&held);
    LS_EQ_INT(held.fsk.bitrate, state.fsk.bitrate);
    LS_EQ_INT(held.config.invert_iq, state.config.invert_iq);
    ls_scr_fm.leave(); board_usual(); lssim_field_pager(0, 0);
    ls_shim_time_set(120000000);
    lssim_rsel_m5 = false;
}

LS_CASE(fm_options_squelch_arrows_step_in_am_tenths)
{
    ls_action_register("fm.sql", "f", LS_CAP_TUNE, fm_test_sql, "Squelch");
    FM.mode = FM_MODE_AM; FM.squelch_tenths = 30;
    ls_scr_fm.enter();
    LS_CHECK(ls_scr_fm.key(LS_TK_CHAR, 'o'));
    picker_find("SQUELCH");
    LS_CHECK(ls_picker_key(LS_TK_RIGHT, 0));
    LS_CHECK(fabsf(s_sql_seen - 31.0f) < 0.001f);
    FM.squelch_tenths = 31;
    LS_CHECK(ls_picker_key(LS_TK_LEFT, 0));
    LS_CHECK(fabsf(s_sql_seen - 30.0f) < 0.001f);
    ls_picker_close(); ls_scr_fm.leave();
}

extern bool ls_scr_labs_tune_marker(uint32_t hz);
LS_CASE(falls_marker_handoff_opens_labs_and_its_direct_control_can_stop)
{
    apps_once(); ls_field_direct(false);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    LS_CHECK(ls_scr_labs_tune_marker(915000000));
    LS_EQ_INT(ls_tui_screen_index_of(&ls_scr_labs),ls_tui_screen_current());
    ls_field_state_t state; ls_field_snapshot(&state);
    LS_EQ_UINT(915000000,state.config.freq_hz);
    LS_EQ_INT(LS_LAB_PACKETS,state.mode); LS_CHECK(state.direct);
    fresh();draw_pane(&ls_scr_labs,PANES[1]);
    LS_CHECK(ls_scr_labs.key(LS_TK_CHAR,'d'));
    ls_field_snapshot(&state); LS_CHECK(!state.direct);
    LS_CHECK(!ls_scr_labs_tune_marker(1580000000));
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
}

#include "ls_mixrf.h"
int ls_mixrf_sim_sends(void);
static void mixrf_frame(tui_rect pane) { ls_shim_time_advance(300000); fresh(); ls_scr_mixrf.draw(&g_sf, pane); }
/* Opening the page starts all three radios; leaving rests them. */
LS_CASE(mixrf_runs_with_its_page)
{
    board_full();
    for (int layout = 0; layout < 2; layout++) {
        const tui_rect pane = PANES[layout]; grid_for(pane);
        ls_mixrf_status_t s;
        ls_rsel_set(LS_RSEL_MIXRF, LS_RSEL_CC1101);
        ls_scr_mixrf.enter(); ls_scr_mixrf.key(LS_TK_CHAR, '1');
        mixrf_frame(pane);
        ls_mixrf_snapshot(&s);
        LS_CHECK(s.sweeping && s.scanning && s.nfc_requested);
        int x, y;
        LS_CHECK(find_text("RECEIVE", &x, &y)); LS_CHECK(ls_scr_mixrf.touch(x, y));
        mixrf_frame(pane); ls_mixrf_snapshot(&s);
        LS_CHECK(!s.sweeping && !s.scanning && !s.nfc_requested);
        LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, 'x'));
        mixrf_frame(pane); ls_mixrf_snapshot(&s);
        LS_CHECK(s.sweeping && s.scanning);
        /* a page runs only its own radio */
        LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, '3'));
        mixrf_frame(pane); ls_mixrf_snapshot(&s);
        LS_CHECK(!s.sweeping && s.scanning && !s.nfc_requested);
        LS_EQ_INT(ls_rsel_get(LS_RSEL_MIXRF), LS_RSEL_NRF24);
        ls_scr_mixrf.leave(); ls_mixrf_snapshot(&s);
        LS_CHECK(!s.sweeping && !s.scanning && !s.nfc_requested);
    }
    board_usual();
}
/* A radio's glass opens its page; a tap on the band stays on that spot; SEND
   sends what was caught, once a press. */
bool ls_mixrf_sim_command(const char *c);
/* Each kind of tag on the NFC page: its name, its technology, what it holds. */
LS_CASE(mixrf_nfc_names_every_kind)
{
    static const struct { const char *step, *name, *tech, *more; } KIND[] = {
        {"mixrf=card:ntag216", "NTAG216", "NFC-A", "north-lake"}, {"mixrf=card:desfire3", "DESFire EV3", "NFC-A", "No message area on it"},
        {"mixrf=card:payment", "Payment card", "NFC-A", "Only named"}, {"mixrf=card:typeb", "ISO 14443-4 card", "NFC-B", "008171"},
        {"mixrf=card:type3", "FeliCa Lite-S", "NFC-F", "88B4"}, {"mixrf=card:type5", "ISO 15693, NXP", "NFC-V", "28 x 4"}};
    const tui_rect panes[] = {{0, 4, 56, 66}, {0, 2, 123, 30}};
    int x, y;
    for (unsigned p = 0; p < 2; p++) {
        for (unsigned i = 0; i < sizeof(KIND) / sizeof(KIND[0]); i++) {
            ls_mixrf_sim_command("mixrf=");
            ls_scr_mixrf.enter(); ls_scr_mixrf.key(LS_TK_CHAR, '4');
            for (int k = 0; k < 4; k++) mixrf_frame(panes[p]);
            ls_mixrf_sim_command(KIND[i].step);
            for (int k = 0; k < 8; k++) mixrf_frame(panes[p]);
            LS_CHECK(find_text(KIND[i].name, &x, &y)); LS_CHECK(find_text(KIND[i].tech, &x, &y)); LS_CHECK(find_text(KIND[i].more, &x, &y));
            ls_scr_mixrf.leave();
        }
        ls_mixrf_sim_command("mixrf=none");
        ls_scr_mixrf.enter(); ls_scr_mixrf.key(LS_TK_CHAR, '4');
        for (int k = 0; k < 4; k++) mixrf_frame(panes[p]);
        LS_CHECK(find_text("The reader does not answer", &x, &y)); LS_CHECK(find_text("Keyboard board not found", &x, &y));
        LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, 'r')); LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, 's'));
        mixrf_frame(panes[p]);
        ls_scr_mixrf.key(LS_TK_CHAR, '1');
        ls_scr_mixrf.leave();
    }
    ls_mixrf_sim_command("mixrf=");
}
LS_CASE(mixrf_touch_holds_and_sends)
{
    board_full();
    const tui_rect pane = PANES[1]; grid_for(pane);
    ls_mixrf_status_t s; int x, y;
    ls_scr_mixrf.enter(); ls_scr_mixrf.key(LS_TK_CHAR, '1');
    mixrf_frame(pane);
    LS_CHECK(find_text("CC1101", &x, &y)); LS_CHECK(ls_scr_mixrf.touch(x, y));
    mixrf_frame(pane); mixrf_frame(pane);
    LS_CHECK(find_text("SWEEPING", &x, &y));
    int ax, ay; LS_CHECK(find_text("[PEAK]", &ax, &ay)); LS_CHECK(ls_scr_mixrf.touch(pane.x + pane.w / 2, ay + 3));
    mixrf_frame(pane); ls_mixrf_snapshot(&s);
    LS_CHECK(s.receive_requested && !s.sweeping);
    LS_EQ_INT(s.frequency / 1000000, 433);
    LS_CHECK(find_text("SEND", &x, &y));
    const int before = ls_mixrf_sim_sends();
    LS_CHECK(ls_scr_mixrf.touch(x, y)); LS_EQ_INT(ls_mixrf_sim_sends(), before + 1);
    LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, 'j'));
    ls_journal_entry_t note; LS_CHECK(ls_field_entry(0, &note));
    LS_EQ_STR(note.title, "Sub-GHz observation");
    /* One Back releases the hold and returns to the receiver overview. */
    LS_CHECK(ls_scr_mixrf.key(LS_TK_ESC, 0)); mixrf_frame(pane); ls_mixrf_snapshot(&s);
    LS_CHECK(s.sweeping && find_text("NRF24", &x, &y));
    LS_CHECK(!ls_scr_mixrf.key(LS_TK_ESC, 0));
    ls_scr_mixrf.leave(); board_usual();
}
LS_CASE(mixrf_restores_view_and_workbench_back_in_both_layouts)
{
    board_full();
    for (int layout = 0; layout < 2; layout++) {
        const tui_rect pane = PANES[layout]; grid_for(pane);
        ls_rsel_set(LS_RSEL_MIXRF, LS_RSEL_NFC); ls_scr_mixrf.enter(); ls_scr_mixrf.key(LS_TK_CHAR, '4');
        mixrf_frame(pane);
        LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, 'c'));
        fresh(); ls_scr_mixrf.draw(&g_sf, pane);
        int x, y; LS_CHECK(find_text("BACK", &x, &y)); LS_CHECK(ls_scr_mixrf.touch(x, y));
        mixrf_frame(pane); LS_CHECK(find_text("ST25R3916", &x, &y));
        ls_scr_mixrf.key(LS_TK_CHAR, 'c'); ls_scr_mixrf.leave(); ls_scr_mixrf.enter();
        mixrf_frame(pane); LS_CHECK(find_text("ST25R3916", &x, &y));
        LS_CHECK(ls_scr_mixrf.key(LS_TK_CHAR, 'v'));
        ls_scr_mixrf.leave();
    }
    board_usual();
}

static void rec_files_draw(tui_surface *sf,tui_rect a){(void)sf;(void)a;}
LS_CASE(record_files_shortcut_and_tab_are_reachable)
{
    static const ls_tui_screen_t files={.name="FILES",.draw=rec_files_draw};
    apps_once();int index=ls_tui_screen_register(&files);LS_CHECK(index>=0);
    ls_scr_rec_tools();LS_CHECK(ls_scr_rec.key(LS_TK_CHAR,'3'));
    const tui_rect pane={1,2,46,63};fresh();grid_for(pane);draw_pane(&ls_scr_rec,pane);
    LS_CHECK(strstr(ls_scr_rec.hint,"G files")!=NULL);
    LS_CHECK(ls_scr_rec.key(LS_TK_CHAR,'g'));LS_EQ_INT(ls_tui_screen_current(),index);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_rec));LS_CHECK(ls_scr_rec.key(LS_TK_CHAR,'3'));
    fresh();draw_pane(&ls_scr_rec,pane);int x,y;LS_CHECK(find_text("FILES",&x,&y));
    LS_CHECK(ls_scr_rec.touch(x,y));LS_EQ_INT(ls_tui_screen_current(),index);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
}

LS_CASE(sky_touch_hits_follow_rows_markers_and_gsv_freshness)
{
    int64_t old=esp_timer_get_time();ls_shim_time_set(1000000);
    ls_gps_state_t g={0};g.last_gsv_us=1000000;g.sat_count=2;
    g.sats[0]=(ls_gps_sat_t){.prn=7,.azimuth=90,.elevation=45,.snr=38};
    g.sats[1]=(ls_gps_sat_t){.prn=9};
    fresh();ls_skyview_draw(&g_sf,PANES[1],&g,0);
    /* PREV and NEXT are the screen's own keys, not a second pair in here. */
    int x,y;LS_CHECK(!find_text("PREV",&x,&y) && !find_text("NEXT",&x,&y));
    LS_CHECK(find_text("@ selected",&x,&y));
    bool plotted=false;
    for(int row=PANES[1].y;row<y;row++) for(int col=PANES[1].x;col<PANES[1].x+PANES[1].w;col++)
        if(g_back[row*W+col].ch=='@') {LS_EQ_INT(0,ls_skyview_touch(col,row));plotted=true;}
    LS_CHECK(plotted);
    LS_CHECK(find_text(" B   9",&x,&y));LS_EQ_INT(1,ls_skyview_touch(x+2,y));
    g.last_sentence_us=5000000;ls_shim_time_set(5000000);
    fresh();ls_skyview_draw(&g_sf,PANES[1],&g,0);
    LS_CHECK(find_text("STALE",&x,&y));LS_EQ_INT(-1,ls_skyview_touch(x,y));
    ls_shim_time_set(old);
}

LS_CASE(dim_timeout_keys_and_touch_are_bounded_in_both_postures)
{
    for (int orientation = 0; orientation < 2; orientation++) {
        const tui_rect pane = PANES[orientation];
        s_dimt = 240;
        settings_open("DISPLAY", pane);
        int c, r;
        /* every time is a key of its own, and sets itself */
        static const struct { const char *t; int s; } T[] = {
            { "15 s", 15 }, { "30 s", 30 }, { "1 min", 60 }, { "2 min", 120 }, { "4 min", 240 } };
        int at[5][2];
        for (int i = 0; i < 5; i++) {
            /* the panel's axis carries the same words, so look right of the box's own label */
            int lc = 0, lr = 0, k = 0;
            LS_CHECK(find_text("Dim after", &lc, &lr));
            const int n = (int)strlen(T[i].t);
            for (r = lr; r < lr + 6 && k < n; r++)
                for (c = lc - 1; c + n < W; c++) {
                    for (k = 0; k < n && g_back[r * W + c + k].ch == T[i].t[k]; k++) {}
                    if (k == n) { r--; break; }
                }
            LS_CHECK_MSG(k == n, "no key for %s", T[i].t);
            at[i][0] = c; at[i][1] = r;
        }
        for (int i = 0; i < 5; i++) {
            LS_CHECK(ls_scr_settings.touch(at[i][0], at[i][1]));
            LS_EQ_INT(T[i].s, s_dimt);
        }
        LS_CHECK(ls_scr_settings.key(LS_TK_ENTER, 0));
        LS_EQ_INT(240, s_dimt);
        LS_CHECK(ls_scr_settings.key(LS_TK_LEFT, 0));
        LS_EQ_INT(120, s_dimt);
        LS_CHECK(ls_scr_settings.key(LS_TK_RIGHT, 0));
        LS_EQ_INT(240, s_dimt);
        s_dimt = 15;
        LS_CHECK(ls_scr_settings.key(LS_TK_LEFT, 0));
        LS_EQ_INT(15, s_dimt);
    }
    s_dimt = 60;
}

typedef struct {
    bool started;
} home_radio_fake_t;

static ls_radio_err_t iq_configure(void *ctx,
                                    const ls_radio_iq_config_t *requested,
                                    ls_radio_iq_config_t *actual)
{
    (void)ctx;
    *actual = *requested;
    return LS_RADIO_OK;
}

static ls_radio_err_t iq_gain(void *ctx, ls_radio_gain_mode_t mode,
                              int gain, int *actual)
{
    (void)ctx;
    (void)mode;
    *actual = gain;
    return LS_RADIO_OK;
}

static ls_radio_err_t stream_start(void *ctx)
{
    ((home_radio_fake_t *)ctx)->started = true;
    return LS_RADIO_OK;
}

static ls_radio_err_t iq_read(void *ctx, void *dst, size_t bytes,
                              uint32_t timeout_ms, size_t *read_bytes)
{
    (void)ctx;
    (void)timeout_ms;
    size_t n = bytes < 4 ? bytes : 4;
    memset(dst, 0x80, n);
    *read_bytes = n;
    return LS_RADIO_OK;
}

static ls_radio_err_t iq_retune(void *ctx, uint64_t requested, bool fast,
                                uint64_t *actual)
{
    (void)ctx;
    (void)fast;
    *actual = requested;
    return LS_RADIO_OK;
}

static ls_radio_err_t stream_stop(void *ctx)
{
    ((home_radio_fake_t *)ctx)->started = false;
    return LS_RADIO_OK;
}

static void cancel_read(void *ctx) { (void)ctx; }

static const ls_radio_driver_ops_t home_iq_ops = {
    .iq_configure = iq_configure,
    .iq_set_gain = iq_gain,
    .iq_start = stream_start,
    .iq_read = iq_read,
    .iq_retune = iq_retune,
    .iq_stop = stream_stop,
    .cancel_read = cancel_read,
};


extern const char *ls_test_userapp_error;

LS_CASE(home_reports_both_receivers_and_labels_adsb_totals)
{
    const int64_t old = esp_timer_get_time();
    ls_shim_time_set(1000000);
    radio_health_init(NULL);
    home_radio_fake_t rtl = {0}, hackrf = {0};
    static const ls_radio_range_t freq[] = {{24000000, 1766000000}};
    static const ls_radio_range_t rate[] = {{225001, 3200000}};
    ls_radio_endpoint_t endpoint = {
        .endpoint_id = LS_RADIO_ENDPOINT_RTL_USB, .name = "RTL-SDR",
        .capabilities = LS_RADIO_RX_IQ_U8,
        .iq_formats = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .frequency_ranges = freq, .frequency_range_count = 1,
        .sample_rate_ranges = rate, .sample_rate_range_count = 1,
        .ops = &home_iq_ops, .driver_ctx = &rtl,
    };
    LS_EQ_INT(ls_radio_endpoint_register(&endpoint), LS_RADIO_OK);
    endpoint.endpoint_id = LS_RADIO_ENDPOINT_HACKRF_USB;
    endpoint.name = "HackRF"; endpoint.driver_ctx = &hackrf;
    LS_EQ_INT(ls_radio_endpoint_register(&endpoint), LS_RADIO_OK);
    ls_radio_requirements_t req = {
        .preferred_endpoint_id = LS_RADIO_ENDPOINT_HACKRF_USB,
        .sample_rate_hz = 2000000, .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .required_caps = LS_RADIO_RX_IQ_U8,
    };
    ls_radio_session_t *session = NULL;
    LS_EQ_INT(ls_radio_acquire("home-test", &req, &session), LS_RADIO_OK);
    ls_radio_iq_config_t config = {
        .center_hz = 1090000000, .sample_rate_hz = 2000000,
        .gain_mode = LS_RADIO_GAIN_AUTO,
    }, actual;
    LS_EQ_INT(ls_radio_iq_configure(session, &config, &actual), LS_RADIO_OK);
    LS_EQ_INT(ls_radio_iq_start(session), LS_RADIO_OK);
    ls_shim_time_set(4000000); radio_health_tick();
    unsigned char bytes[4]; size_t read_bytes;
    LS_EQ_INT(ls_radio_iq_read(session, bytes, sizeof(bytes), 0, &read_bytes), LS_RADIO_OK);
    ls_shim_time_set(5000000); radio_health_tick();
    home_group(1);
    fresh(); draw_pane(&ls_scr_home,PANES[0]);
    int x,y;
    LS_CHECK(find_text("RTL-SDR",&x,&y));
    LS_CHECK(find_text("HACKRF",&x,&y));
    LS_CHECK(find_text("4 B/s",&x,&y));
    LS_CHECK(find_text("ADS-B RATE",&x,&y));
    LS_CHECK(find_text("ADS-B CRC TOTAL",&x,&y));
    radio_health_note_fault(LS_RADIO_ENDPOINT_HACKRF_USB);
    ls_shim_time_set(6000000); radio_health_tick();
    radio_health_snapshot_t health;
    LS_CHECK(radio_health_get(LS_RADIO_ENDPOINT_HACKRF_USB,&health));
    LS_CHECK(health.state != RH_OK);
    fresh(); draw_pane(&ls_scr_home,PANES[0]);
    LS_CHECK(find_text("HACKRF",&x,&y));
    char line[W+1]; row_text(y,line,sizeof(line));
    LS_CHECK(strstr(line,radio_health_state_name(health.state)) != NULL);
    ls_radio_release(session);
    ls_radio_endpoint_unregister(LS_RADIO_ENDPOINT_HACKRF_USB);
    ls_radio_endpoint_unregister(LS_RADIO_ENDPOINT_RTL_USB);
    ls_shim_time_set(old);
}

LS_CASE(home_user_named_home_launches_and_error_details_are_reachable)
{
    apps_once();
    /* USER shows the load error alongside the installed card app named "home". */
    ls_test_userapp_error = "bad.lsapp line 3: expected key=value";
    home_group(8);
    fresh(); draw_pane(&ls_scr_home,PANES[1]);
    int x,y;
    LS_CHECK(find_text("SD app error",&x,&y));
    LS_CHECK(find_text("bad.lsapp line 3",&x,&y));
    LS_CHECK(ls_scr_home.touch(x,y));
    fresh(); draw_pane(&ls_scr_home,PANES[1]);
    LS_CHECK(find_text("expected key=value",&x,&y));
    LS_CHECK(ls_scr_home.key(LS_TK_ESC,0));
    const ls_app_t app = {
        .id = "home", .name = "home", .cat = LS_APP_USER,
        .screen = &ls_scr_fm, .doc = &k_fixture_doc,
    };
    const int screen = ls_app_register(&app);
    LS_CHECK(screen >= 0);
    for (int p = 0; p < 2; p++) {
        home_group(8);
        fresh(); draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_text("USER",&x,&y));
        LS_CHECK(find_tile_text("home",&x,&y));
        LS_CHECK(find_text("SD app error",&x,&y));
        LS_CHECK(ls_scr_home.key(LS_TK_CHAR,'e'));
        fresh(); draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_text("expected key=value",&x,&y));
        LS_CHECK(ls_scr_home.touch(x,y));
        fresh(); draw_pane(&ls_scr_home,PANES[p]);
        LS_CHECK(find_tile_text("home",&x,&y));
        LS_CHECK(ls_scr_home.touch(x,y));
        LS_EQ_INT(ls_tui_screen_current(),screen);
        LS_CHECK(ls_app_current() && ls_app_current()->cat == LS_APP_USER);
        ls_anim_cancel();
        ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    }
    ls_test_userapp_error = NULL;
    ls_app_unregister(app.id);
    home_group(1);
}

static unsigned switch_locks, switch_spi, switch_nvs;
void __wrap_ls_lora_hw_lock(void) { switch_locks++; }
int __wrap_spi_device_transmit(void *dev, void *transaction)
{ (void)dev; (void)transaction; switch_spi++; return -1; }
int __wrap_spi_device_polling_transmit(void *dev, void *transaction)
{ (void)dev; (void)transaction; switch_spi++; return -1; }
#define NVS_TRIPWIRE(type, value_type) \
    int __wrap_nvs_set_##type(unsigned handle, const char *key, value_type value) \
    { (void)handle; (void)key; (void)value; switch_nvs++; return -1; }
NVS_TRIPWIRE(u8, uint8_t)
NVS_TRIPWIRE(i8, int8_t)
NVS_TRIPWIRE(u32, uint32_t)
NVS_TRIPWIRE(i32, int32_t)
NVS_TRIPWIRE(u64, uint64_t)
#define NVS_READ_TRIPWIRE(type, value_type) \
    int __wrap_nvs_get_##type(unsigned handle, const char *key, value_type *value) \
    { (void)handle; (void)key; (void)value; switch_nvs++; return -1; }
NVS_READ_TRIPWIRE(u8, uint8_t)
NVS_READ_TRIPWIRE(i8, int8_t)
NVS_READ_TRIPWIRE(u32, uint32_t)
NVS_READ_TRIPWIRE(i32, int32_t)
NVS_READ_TRIPWIRE(u64, uint64_t)
int __wrap_nvs_commit(unsigned handle) { (void)handle; switch_nvs++; return -1; }

#include "switch_budget.h"
#include "ls_calls.h"
LS_CASE(fm_enter_leave_has_zero_allocation_budget)
{
    ls_calls_leave();
    FM.mode = FM_MODE_LISTEN; ls_opt_close();
    switch_locks = switch_spi = switch_nvs = 0;
    for (int visit = 0; visit < 4; ++visit) {
        switch_budget_begin();
        ls_scr_fm.enter();
        fresh(); ls_scr_fm.draw(&g_sf, PANES[1]);
        ls_scr_fm.leave();
        LS_EQ_UINT(switch_budget_end(), 0); /* N = 0 bytes */
        LS_EQ_UINT(switch_locks + switch_spi + switch_nvs, 0);
    }
}

/* NOTES: three keys on the face; COMPASS is not one of them. */
LS_CASE(notes_bar_carries_the_keys_used_on_the_move)
{
    board_full();
    for (int layout = 0; layout < 2; layout++) {
        const tui_rect pane = PANES[layout]; grid_for(pane);
        ls_scr_notes.enter();
        fresh(); ls_scr_notes.draw(&g_sf, pane);
        int x, y;
        LS_EQ_INT(ls_btn_count_slot(0), 4);
        LS_CHECK(find_text("NEW", &x, &y));
        LS_CHECK(find_text("PLACES", &x, &y));
        LS_CHECK(!find_text("COMPASS", &x, &y));
        ls_scr_notes.leave();
    }
    board_usual();
}

/* ---------------------------------------------------------------- FREQS -- */

/* The heat steps of the RF maps, without the survey that ls_rfmap.c draws. */
uint8_t ls_rfmap_hue(int s) { static const uint8_t hue[5] = { 12, 6, 10, 14, 9 }; return hue[s < 0 ? 0 : s > 4 ? 4 : s]; }
char ls_rfmap_glyph(int s) { return ".:+*#"[s < 0 ? 0 : s > 4 ? 4 : s]; }
#include "ls_freqs.h"
#include "ls_notify.h"
#include "ls_wireless.h"
void ls_wireless_get(ls_wireless_snapshot_t *out) { memset(out, 0, sizeof(*out)); }
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define freqs_mkdir(p) _mkdir(p)
#else
#define freqs_mkdir(p) mkdir((p), 0775)
#endif
extern const ls_tui_screen_t ls_scr_freqs;
extern int freqs_fake_scanner_loaded;
static uint32_t s_freqs_view;
uint32_t settings_get_freqs_view(void) { return s_freqs_view; }
void settings_set_freqs_view(uint32_t v) { s_freqs_view = v; }
static uint32_t s_freqs_p25_hz;
void lakeshark_p25_set_freq(uint32_t hz) { s_freqs_p25_hz = hz; }

/* A card of its own for each case: the fixture banks, copied, so a save or a
   delete never reaches the fixtures. */
static const char *freqs_card(void)
{
    static const char *dir = "build/test_tui_freqs_card";
    static const char *const FILES[] = { "cordoba.csv", "mine.csv" };
    char path[256];
    freqs_mkdir("build");
    freqs_mkdir(dir);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        remove(path);
    }
    if (d) closedir(d);
    for (unsigned i = 0; i < sizeof(FILES) / sizeof(FILES[0]); i++) {
        char from[256], buf[4096];
        snprintf(from, sizeof(from), "%s/%s", LSSIM_FREQS_DIR, FILES[i]);
        snprintf(path, sizeof(path), "%s/%s", dir, FILES[i]);
        FILE *a = fopen(from, "rb"), *b = a ? fopen(path, "wb") : NULL;
        size_t n;
        while (a && b && (n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
        if (a) fclose(a);
        if (b) fclose(b);
    }
    ls_freqs_set_root(dir);
    ls_freqs_dirty();          /* a new card: read it again on the way in */
    ls_freqs_register();
    return dir;
}

/* Enter FREQS and draw until the card has been read. */
static void freqs_open(tui_rect pane)
{
    apps_once();
    grid_for(pane);
    ls_scr_freqs.enter();
    for (int i = 0; i < 40; i++) { fresh(); ls_scr_freqs.draw(&g_sf, pane); if (!ls_freqs_loading()) break; }
    fresh();
    ls_scr_freqs.draw(&g_sf, pane);
}

static char s_freqs_mode[16];
static long s_freqs_hz;
static ls_act_status_t freqs_test_submode(const ls_args_t *in, ls_val_t *out)
{ (void)out; snprintf(s_freqs_mode, sizeof(s_freqs_mode), "%s", in->v[0].s); return LS_ACT_OK; }
static ls_act_status_t freqs_test_hz(const ls_args_t *in, ls_val_t *out)
{ (void)out; s_freqs_hz = in->v[0].i; return LS_ACT_OK; }

/* The face: the bank and the entry in the header, four filters, the list,
   and four keys under the thumb - in both postures, inside the pane. */
LS_CASE(freqs_face_carries_header_filters_list_and_four_keys)
{
    freqs_card();
    s_gps_fix = false;
    for (int layout = 0; layout < 2; layout++) {
        const tui_rect pane = PANES[layout];
        freqs_open(pane);
        int x, y;
        LS_CHECK(find_text("ALL BANKS", &x, &y));
        LS_CHECK(find_text("21 of 21", &x, &y));
        LS_CHECK(find_text("CORDOBA TWR", &x, &y));
        { char under[W + 1]; LS_CHECK(find_text("NEAR", &x, &y)); row_text(y + 1, under, sizeof(under));
          LS_CHECK(strstr(under, "OFF") != NULL); }
        LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_SCREEN), 4);
        LS_EQ_INT(ls_btn_count_slot(LS_BTN_SLOT_QUICK), 5); /* the quick row gained a HERE filter with the data packs */
        LS_CHECK(find_text("TUNE", &x, &y));
        LS_CHECK(find_text("OPTIONS", &x, &y));
        LS_EQ_INT(escaped(pane), 0);
    }
    /* Smaller panes say so instead of spilling. */
    for (int p = 2; p < N_PANES; p++) {
        grid_for(PANES[p]);
        fresh();
        ls_scr_freqs.draw(&g_sf, PANES[p]);
        LS_EQ_INT(escaped(PANES[p]), 0);
    }
}

/* The ruler has a mark for every place on the band and a tap on it picks what
   is there; every entry shown has a line of hours, recorded or not, and a tap
   on one picks it. */
LS_CASE(freqs_ruler_and_busy_hours_pick_entries)
{
    freqs_card();
    s_gps_fix = false;
    for (int layout = 0; layout < 2; layout++) {
        const tui_rect pane = PANES[layout];
        freqs_open(pane);
        int x, y, lit = -1, first = -1, bx, by;
        LS_CHECK(find_text("BAND", &x, &y));
        /* Locate the scale under the lit mark. In landscape the
           filters run across both panes, below the detail card. */
        int marks = -1;
        for (int r = pane.y; r + 2 < pane.y + pane.h && marks < 0; r++)
            for (int c = pane.x; c < pane.x + pane.w; c++)
                if (g_back[r * W + c].ch == LS_TUI_BLOCK_FULL && g_back[(r + 1) * W + c].ch == '^') marks = r;
        LS_CHECK(marks >= 0);
        if (marks < 0) continue;
        for (int c = pane.x; c < pane.x + pane.w * (layout ? 1 : 0) + (layout ? 0 : 44); c++) {
            const tui_cell *at = &g_back[marks * W + c];      /* '#' is the test's own empty cell */
            if (at->ch == LS_TUI_BLOCK_FULL) lit = c;
            else if ((at->ch == '|' || at->ch == 'H') && first < 0) first = c;
        }
        LS_CHECK_MSG(lit >= 0 && first >= 0, "ruler: lit %d, first %d", lit, first);
        LS_CHECK(find_text("NOT RECORDED YET", &bx, &by));
        LS_CHECK(ls_scr_freqs.touch(first, marks));
        fresh(); ls_scr_freqs.draw(&g_sf, pane);
        LS_CHECK_MSG(g_back[marks * W + first].ch == LS_TUI_BLOCK_FULL, "the tapped mark is not the lit one");
        LS_CHECK(find_text("BUSY HOURS", &bx, &by));
        LS_CHECK(find_text("NOT RECORDED YET", &x, &y));
        LS_EQ_INT(y, by);                                 /* same place for every entry */
        LS_CHECK(ls_scr_freqs.touch(bx + 4, by + 1));     /* the strip on top: an entry before the picked */
        fresh(); ls_scr_freqs.draw(&g_sf, pane);
        for (int i = 0; i < 40; i++) ls_scr_freqs.key(LS_TK_UP, 0);     /* the cursor is kept: leave it at the top */
        fresh(); ls_scr_freqs.draw(&g_sf, pane);
        LS_EQ_INT(escaped(pane), 0);
    }
}

/* NEAR without a fix says NO FIX and hides nothing; with one it keeps what
   has a place within reach, nearest first. */
LS_CASE(freqs_near_says_no_fix_honestly_and_filters_with_one)
{
    freqs_card();
    const tui_rect pane = PANES[1];
    s_gps_fix = false;
    freqs_open(pane);
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'n'));
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    int x, y;
    LS_CHECK(find_text("NO FIX", &x, &y));
    LS_CHECK(find_text("21 of 21", &x, &y));
    s_gps_fix = true; s_gps_lat = -31.4167; s_gps_lon = -64.1833;
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    { char under[W + 1]; LS_CHECK(find_text("NEAR", &x, &y)); row_text(y + 1, under, sizeof(under));
      LS_CHECK(strstr(under, " ON ") && !strstr(under, "NO FIX")); }   /* the value under the label */
    LS_CHECK(find_text("12 of 21", &x, &y));
    LS_CHECK(find_text("NEAREST", &x, &y));
    LS_CHECK(find_text("TRONCAL PROVINCIAL", &x, &y));    /* the nearest, at the top */
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'n'));
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    LS_CHECK(find_text("21 of 21", &x, &y));
    LS_CHECK(find_text("AS LISTED", &x, &y));            /* the order it had */
    s_gps_fix = false; s_gps_lat = 28.6955; s_gps_lon = -81.0930;
}

/* FIND narrows by name, tag, group or MHz; ESC clears it. */
LS_CASE(freqs_find_narrows_and_esc_clears)
{
    freqs_card();
    const tui_rect pane = PANES[1];
    freqs_open(pane);
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'f'));
    LS_CHECK(ls_keyboard_active());
    for (const char *p = "saco"; *p; p++) ls_keyboard_key(LS_TK_CHAR, *p);
    ls_keyboard_key(LS_TK_ENTER, 0);
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    int x, y;
    LS_CHECK(find_text("4 of 21", &x, &y));
    LS_CHECK(ls_scr_freqs.key(LS_TK_ESC, 0));
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    LS_CHECK(find_text("21 of 21", &x, &y));
}

/* TUNE hands each mode to the app that hears it: NFM to FM as NFM on the
   carrier, and a mode with no decoder here stays put and says why. */
LS_CASE(freqs_tune_hands_nfm_to_fm_and_explains_lrpt)
{
    freqs_card();
    ls_action_register("fm.submode", "s", LS_CAP_TUNE, freqs_test_submode, "test");
    ls_action_register("fm.freq_hz", "i", LS_CAP_TUNE, freqs_test_hz, "test");
    const tui_rect pane = PANES[1];
    freqs_open(pane);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'f'));
    for (const char *p = "146.94"; *p; p++) ls_keyboard_key(LS_TK_CHAR, *p);
    ls_keyboard_key(LS_TK_ENTER, 0);
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    s_freqs_mode[0] = 0; s_freqs_hz = 0;
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 't'));
    LS_EQ_STR(s_freqs_mode, "listen");
    LS_EQ_INT(s_freqs_hz, 146940000);
    LS_EQ_INT(ls_tui_screen_current(), ls_tui_screen_index_of(&ls_scr_fm));
    ls_anim_cancel();
    LS_CHECK(ls_scr_freqs.key(LS_TK_ESC, 0));
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'f'));
    for (const char *p = "lrpt"; *p; p++) ls_keyboard_key(LS_TK_CHAR, *p);
    ls_keyboard_key(LS_TK_ENTER, 0);
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 't'));
    LS_EQ_INT(ls_tui_screen_current(), ls_tui_screen_index_of(&ls_scr_home));
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    int x, y;
    LS_CHECK(find_text("no LRPT decoder", &x, &y));
    LS_CHECK(find_text("NOT HERE", &x, &y));
    LS_CHECK(ls_scr_freqs.key(LS_TK_ESC, 0));
}

/* TUNE on an OOK or FSK entry opens SUB-GHZ and LISTENs there - once its
   receiver is ready, not on the frame the app opens, when WATCH is still
   refused; and an OOK entry puts the LR2021 back on OOK. */
bool ls_scr_subghz_listen(uint32_t hz, const char *mode);
void rec_watch_sim_ready(bool ready);
LS_CASE(freqs_tune_into_subghz_waits_for_the_receiver_and_sets_the_mode)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_exp_fake_lora_chip(LS_LORA_CHIP_LR20XX);
    rec_watch_set_lr_fsk(true);
    LS_CHECK(ls_scr_subghz_listen(433920000u, "OOK"));
    LS_EQ_INT(ls_tui_screen_current(), ls_tui_screen_index_of(&ls_scr_subghz));
    ls_anim_cancel();
    rec_watch_sim_ready(false);
    tui_rect pane={1,2,46,63};
    subghz_draw(pane);
    LS_CHECK(!rec_watch_enabled());
    rec_watch_sim_ready(true);
    subghz_draw(pane);
    LS_CHECK(rec_watch_enabled());
    LS_EQ_INT(rec_get_freq(), 433920000);
    LS_CHECK(!rec_watch_lr_fsk());
    subghz_settle(pane);
    int x,y;
    LS_CHECK(find_text("from FREQS",&x,&y));
    rec_watch_enable(false);
    rec_watch_select_source(REC_SOURCE_RTL);
    ls_exp_fake_lora_chip(LS_LORA_CHIP_SX126X);
    ls_scr_subghz.leave();
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
}

/* READ opened while the captures still come off the card starts by itself
   once they are in - unless the reader has left the page by then. */
LS_CASE(subghz_read_listens_once_its_list_is_in)
{
    tui_rect pane={1,2,46,63};
    for(int left=0;left<2;left++) {
        rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
        ls_scr_subghz.enter();
        rec_watch_sim_ready(false);
        subghz_draw(pane);
        LS_CHECK(ls_scr_subghz.key(LS_TK_CHAR,'1'));
        subghz_draw(pane);
        LS_CHECK(!rec_watch_enabled());
        if(left){LS_CHECK(ls_scr_subghz.key(LS_TK_ESC,0));subghz_draw(pane);}
        rec_watch_sim_ready(true);
        subghz_draw(pane);subghz_draw(pane);
        LS_CHECK(rec_watch_enabled()==!left);
        ls_scr_subghz.leave();
        rec_watch_enable(false);
    }
    rec_watch_select_source(REC_SOURCE_RTL);
}

/* The same hand-off with a WATCH that will not stop: the LR2021 cannot
   change mode under it, so it says so instead of listening in the old one. */
void rec_watch_sim_refuse_off(bool refuse);
LS_CASE(freqs_tune_into_subghz_does_not_listen_in_the_wrong_mode)
{
    rec_watch_enable(false);rec_watch_select_source(REC_SOURCE_SX1262);
    ls_exp_fake_lora_chip(LS_LORA_CHIP_LR20XX);
    rec_watch_set_lr_fsk(true);
    rec_set_freq(433920000u);
    rec_watch_sim_ready(true);
    LS_CHECK(rec_watch_enable(true));
    rec_watch_sim_refuse_off(true);
    LS_CHECK(ls_scr_subghz_listen(433920000u, "OOK"));
    ls_anim_cancel();
    tui_rect pane={1,2,46,63};
    subghz_draw(pane);
    LS_CHECK(rec_watch_lr_fsk());
    subghz_settle(pane);
    int x,y;
    LS_CHECK(!find_text("from FREQS",&x,&y));
    LS_CHECK(find_text("Stop WATCH",&x,&y));
    rec_watch_sim_refuse_off(false);
    rec_watch_enable(false);
    rec_watch_select_source(REC_SOURCE_RTL);
    ls_exp_fake_lora_chip(LS_LORA_CHIP_SX126X);
    ls_scr_subghz.leave();
    ls_tui_screen_show(ls_tui_screen_index_of(&ls_scr_home));
    ls_anim_cancel();
}

/* SAVE from any app goes through freq.save into mine.csv, and says so in a
   banner on the next frame; FREQS lists it the next time it draws. */
LS_CASE(freqs_save_from_another_app_lands_in_mine_with_a_banner)
{
    const char *dir = freqs_card();
    char msg[96], path[256];
    LS_CHECK(ls_freqs_offer(433920000u, "OOK", NULL, "subghz", msg, sizeof(msg)));
    LS_CHECK(strstr(msg, "433.920") != NULL);
    ls_freqs_tick();
    LS_CHECK(ls_notify_showing());
    ls_notify_clear();
    snprintf(path, sizeof(path), "%s/mine.csv", dir);
    FILE *f = fopen(path, "r");
    char text[2048] = "";
    if (f) { text[fread(text, 1, sizeof(text) - 1, f)] = 0; fclose(f); }
    LS_CHECK(strstr(text, "433.920,OOK,,SUBGHZ 433.920,MINE,subghz") != NULL);
    LS_CHECK(!ls_freqs_offer(433920000u, "NOPE", NULL, "subghz", msg, sizeof(msg)));
    freqs_open(PANES[1]);
    int x, y;
    LS_CHECK(find_text("22 of 22", &x, &y));

}

/* A reload empties the set and fills it again over several frames. A list
   scrolled past what has come back in must not draw entries that are gone:
   SAVE NEW, an edit, RELOAD, IMPORT or a console save on a big card used to
   take FREQS down. The cursor finds its entry again when it is back. */
LS_CASE(freqs_reload_under_a_scrolled_list_draws_and_keeps_the_cursor)
{
    const char *dir = freqs_card();
    char path[256];
    snprintf(path, sizeof(path), "%s/big.csv", dir);
    FILE *f = fopen(path, "w");
    LS_CHECK(f != NULL);
    if (!f) return;
    fputs("freq_mhz,mode,bw_khz,name,group\n", f);
    for (int i = 0; i < 300; i++) fprintf(f, "%.4f,NFM,,BIG %03d,TEST\n", 150.0 + i * 0.0125, i);
    fclose(f);
    const tui_rect pane = PANES[1];
    freqs_open(pane);
    for (int i = 0; i < 40 && ls_freqs_loading(); i++) { fresh(); ls_scr_freqs.draw(&g_sf, pane); }
    int x, y;
    LS_CHECK(find_text("321 of 321", &x, &y));
    int at = -1;   /* AS LISTED with nothing filtered: the order it loaded in */
    for (int i = 0; i < ls_freqs_count(); i++) if (!strcmp(ls_freqs_at(i)->name, "BIG 250")) at = i;
    LS_CHECK(at >= 250);
    for (int i = 0; i < 400; i++) ls_scr_freqs.key(LS_TK_UP, 0);
    for (int i = 0; i < at; i++) ls_scr_freqs.key(LS_TK_DOWN, 0);
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    LS_CHECK(find_text("BIG 250", &x, &y));
    char msg[96];
    LS_CHECK(ls_freqs_offer(433920000u, "OOK", NULL, "subghz", msg, sizeof(msg)));
    ls_freqs_tick();
    ls_notify_clear();
    /* One frame in: the reload has read a pump's worth, far short of 250. */
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    LS_CHECK(ls_freqs_loading());
    LS_CHECK(ls_freqs_count() < 250);
    for (int i = 0; i < 40 && ls_freqs_loading(); i++) { fresh(); ls_scr_freqs.draw(&g_sf, pane); }
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    LS_CHECK(find_text("322 of 322", &x, &y));
    LS_CHECK(find_text("BIG 250", &x, &y));
    /* RELOAD and IMPORT load straight from a key, between frames. */
    ls_freqs_load(ls_freqs_which());
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    for (int i = 0; i < 40 && ls_freqs_loading(); i++) { fresh(); ls_scr_freqs.draw(&g_sf, pane); }
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    LS_CHECK(find_text("322 of 322", &x, &y));
    LS_CHECK(find_text("BIG 250", &x, &y));
    LS_EQ_INT(escaped(pane), 0);
}

/* IMPORT opens the bank it made, and still does when the file had lines it
   could not read and the sentence ends in a line number, not the bank. */
LS_CASE(freqs_import_with_skipped_lines_opens_the_new_bank)
{
    const char *dir = freqs_card();
    char path[256];
    snprintf(path, sizeof(path), "%s/import", dir);
    freqs_mkdir(path);
    snprintf(path, sizeof(path), "%s/import/tower.csv", dir);
    FILE *f = fopen(path, "w");
    LS_CHECK(f != NULL);
    if (!f) return;
    fputs("freq_mhz,mode,name\n118.1,AM,TWR ONE\nbad,AM,X\n119.1,AM,TWR TWO\n", f);
    fclose(f);
    const tui_rect pane = PANES[1];
    freqs_open(pane);
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'k'));
    LS_CHECK(ls_picker_active());
    picker_row(ls_freqs_banks() + 2);
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_CHECK(ls_picker_active());
    picker_row(0);
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_EQ_STR(ls_freqs_imported(), "tower");
    LS_EQ_INT(ls_freqs_which(), ls_freqs_bank_find("tower"));
    for (int i = 0; i < 40 && ls_freqs_loading(); i++) { fresh(); ls_scr_freqs.draw(&g_sf, pane); }
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    int x, y;
    LS_CHECK(find_text("TOWER", &x, &y));
    LS_CHECK(find_text("1 skipped", &x, &y));
    remove(path);
    ls_freqs_load(LS_FREQS_ALL);
}

/* LOAD INTO SCANNER replaces the scanner's list, so it asks twice; what it
   loads is the NFM and P25 in view, through the scanner's own parser. */
LS_CASE(freqs_load_into_scanner_asks_twice_and_loads_nfm_p25)
{
    freqs_card();
    const tui_rect pane = PANES[1];
    freqs_open(pane);
    freqs_fake_scanner_loaded = -1;
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'o'));
    LS_CHECK(ls_picker_active());
    picker_find("LOAD INTO SCANNER");
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    LS_EQ_INT(freqs_fake_scanner_loaded, -1);           /* once: only asked */
    LS_CHECK(ls_scr_freqs.key(LS_TK_CHAR, 'o'));
    picker_find("LOAD INTO SCANNER");
    LS_CHECK(ls_picker_key(LS_TK_ENTER, 0));
    /* cordoba: four NFM and a P25; mine: one NFM. */
    LS_EQ_INT(freqs_fake_scanner_loaded, 6);
    fresh(); ls_scr_freqs.draw(&g_sf, pane);
    int x, y;
    LS_CHECK(find_text("Imported 6 channels", &x, &y));
}

static int notice_acted;
static void notice_act(uint32_t item, int action) { (void)item; notice_acted = action; }

LS_CASE(a_square_face_keeps_a_notice_to_two_rows_under_the_bar)
{
    static tui_cell cells[45 * 27];
    tui_surface sf = { .w = 45, .h = 27, .back = cells };
    ls_notice_t n = { .screen = -1, .accent = TUI_YELLOW, .steady = true, .activate = notice_act };
    snprintf(n.title, sizeof(n.title), "AFTER A CRASH");
    snprintf(n.body, sizeof(n.body), "LakeShark restarted after a crash. Send the report so it gets fixed?");
    snprintf(n.actions[0], sizeof(n.actions[0]), "SEND");
    snprintf(n.actions[1], sizeof(n.actions[1]), "NOT NOW");
    const tui_rect area = tui_rect_make(0, 1, 45, 26);
    ls_btn_deck_set(true);
    const struct { int col, row, action; bool taken; } tap[] = {
        { 4, 2, 0, true }, { 14, 2, 1, true }, { 14, 3, 1, true },
        { 4, 0, -9, false }, { 4, 4, -9, false }, { 41, 2, -9, true },   /* the status bar; the tiles; [X] */
    };
    for (unsigned i = 0; i < sizeof(tap) / sizeof(tap[0]); i++) {
        ls_notify_clear();
        ls_notify_post_quiet(&n);
        ls_notify_draw(&sf, area);
        notice_acted = -9;
        LS_EQ_INT(tap[i].taken, ls_notify_touch(tap[i].col, tap[i].row));
        LS_EQ_INT(tap[i].action, notice_acted);
    }
    ls_btn_deck_set(false);
    ls_notify_clear();
}

/* The square receiver pages: a heard station's range reads in miles with its
   age, and pages that land while the list is scrolled leave the row under the
   eye where it was. */
#include "ls_square_tune.h"
#include "rx_panels/rx_pages.h"
static fm_page_t sq_pages[24];
static int sq_page_n;
static int sq_count(void) { return sq_page_n; }
static const fm_page_t *sq_at(int i) { return i >= 0 && i < sq_page_n ? &sq_pages[sq_page_n - 1 - i] : NULL; }
LS_CASE(square_pages_hold_their_place_and_ranges_are_miles)
{
    char t[24];
    ls_shim_time_set(400000000);
    ls_sq_where(t, sizeof(t), 1.609344, 315.0, 400000000 - 185000000LL);
    LS_CHECK_MSG(!strcmp(t, "1.0 mi NW  3 min"), "%s", t);
    ls_sq_where(t, sizeof(t), -1, 0, 400000000 - 5000000LL);
    LS_CHECK_MSG(!strcmp(t, "5s"), "%s", t);
    putenv("LSSIM_METRIC=1");
    ls_sq_range(t, sizeof(t), 1.44); LS_CHECK_MSG(!strcmp(t, "1.4 km"), "%s", t);
    putenv("LSSIM_METRIC=");
    ls_sq_speed(t, sizeof(t), 100); LS_CHECK_MSG(!strcmp(t, "62 mph"), "%s", t);

    static const rx_pages_src_t SRC = { sq_count, sq_at };
    rx_pages_t v = { 0 };
    for (sq_page_n = 0; sq_page_n < 20; sq_page_n++)
        sq_pages[sq_page_n] = (fm_page_t){ .ts_us = 1000000LL * sq_page_n, .address = 100 + sq_page_n, .type = 'A' };
    fresh();
    const tui_rect r = tui_rect_make(0, 1, 45, 22);
    rx_pages_square(&v, &SRC, NULL, NULL, &g_sf, r, NULL);
    LS_EQ_INT(v.top, 0);
    v.top = 5; v.top_ts = sq_at(5)->ts_us; v.top_addr = sq_at(5)->address;
    const uint32_t under = sq_at(5)->address;
    for (int k = 0; k < 2; k++, sq_page_n++)
        sq_pages[sq_page_n] = (fm_page_t){ .ts_us = 1000000LL * sq_page_n, .address = 100 + sq_page_n, .type = 'N' };
    rx_pages_square(&v, &SRC, NULL, NULL, &g_sf, r, NULL);
    LS_EQ_INT(v.top, 7);
    LS_EQ_INT(sq_at(v.top)->address, under);
    LS_EQ_INT(v.free.h, 0);

    /* An idle codeword is no mark: the row under the title is empty until an
       address or words come. */
    static rx_tape_t tape = { .n = 43 };
    const rx_pager_counts_t pc = { .sync = true, .tape = true };
    const int had = sq_page_n;
    sq_page_n = 0;
    for (int k = 0; k < 2; k++) {
        tape.mark[42] = (uint8_t)k;
        fresh();
        v = (rx_pages_t){ 0 };
        rx_pages_square(&v, &SRC, &tape, &pc, &g_sf, r, NULL);
        int marks = 0;
        for (int c = 0; c < 45; c++) marks += g_back[2 * W + c].ch != SENTINEL;
        LS_EQ_INT(marks, k);
    }
    sq_page_n = had;

    /* Few pages, or none, leave rows for the channel's level. */
    for (sq_page_n = 0; sq_page_n < 3; sq_page_n++) {
        v = (rx_pages_t){ 0 };
        rx_pages_square(&v, &SRC, NULL, NULL, &g_sf, r, NULL);
        LS_CHECK_MSG(v.free.h >= 10 && v.free.y + v.free.h == r.y + r.h, "%d pages leave %d", sq_page_n, v.free.h);
    }
    /* Today is the time alone, an older day carries its date. */
    ls_sq_when(t, sizeof(t), time(NULL));
    LS_CHECK_MSG(strchr(t, ':') && !strchr(t, ' '), "%s", t);
    ls_sq_when(t, sizeof(t), time(NULL) - 40 * 86400);
    LS_CHECK_MSG(strchr(t, ' ') && strlen(t) <= 13, "%s", t);
}
/* The scanner on the square glass: what it will visit with a key that starts
   it, a tap on a channel leaves it out, and the running keys take over. */
LS_CASE(the_square_scanner_starts_and_stops_under_a_thumb)
{
    scan_channels_clear();
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    ls_radio_panel_t panel = { .focus = -1 };
    ls_radio_view_t view = { .fm = true, .frequency = 154785000, .mode = "NFM" };
    view.receiver.receiver_streaming = true;
    const tui_rect pane = { 0, 1, 45, 22 };
    int x, y;
    ls_btn_deck_set(true);
    fresh(); ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_CHECK(!find_text("TAP SCAN", &x, &y));
    LS_CHECK(find_text("no saved channels", &x, &y));
    LS_CHECK(find_text("SAVE", &x, &y));
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_EQ_INT(scan_channels_count(), 1);
    LS_CHECK(!panel.lists);
    scan_channel_add("COUNTY FIRE", 154430000, SCAN_MODE_NFM, 1);
    fresh(); ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_CHECK(find_text("2 channels", &x, &y));
    LS_CHECK(find_text("COUNTY FIRE", &x, &y));
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_CHECK(!(scan_channel_get(1)->flags & SCAN_FLAG_ENABLED));
    fresh(); ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_CHECK(find_text("1 channel ", &x, &y));
    LS_CHECK(find_text("BAND", &x, &y));
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_EQ_INT(scan_engine_get_source(), SCAN_SRC_BAND);
    fresh(); ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_CHECK(find_text("START", &x, &y));
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_CHECK(scan_engine_active());
    fresh(); ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_CHECK(!find_text("START", &x, &y));
    LS_CHECK(find_text("HOLD", &x, &y));
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_CHECK(scan_engine_manual_hold());
    LS_CHECK(find_text("STOP", &x, &y));
    ls_radio_panel_touch(&panel, &view, x, y);
    LS_CHECK(!scan_engine_active());
    /* More channels than the panel can hold a row for stay inside it. */
    for (int i = 0; i < 90; i++) scan_channel_add("MANY", 150000000 + 12500 * i, SCAN_MODE_NFM, 0);
    scan_engine_set_source(SCAN_SRC_CHANNELS);
    fresh(); ls_radio_panel_draw(&panel, &view, &g_sf, pane);
    LS_EQ_INT(panel.count, (int)(sizeof(panel.visible) / sizeof(panel.visible[0])));
    scan_channels_clear();
    ls_btn_deck_set(false);
}
