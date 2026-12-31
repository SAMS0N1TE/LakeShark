

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "screens/main/p25_calls_live.h"
#include <stdio.h>
#include <math.h>
#include "perf.h"

#include "esp_timer.h"
#include "esp_err.h"
#include "ls_theme.h"
#include "ls_radio_select.h"
#include "ls_lora.h"
#include "ls_gps.h"

#include "apps/rec/rec_state.h"
#include "apps/fm/fm_state.h"
#include "ls_imu.h"
#include "ls_gauge.h"
#include "p25_state.h"
#include "ls_track_log.h"
#include "apps/p25/p25_program.h"

/* ------------------------------------------------------------ settings -- */

static int s_bright = 60, s_vol = 75, s_dimt = 60, s_boot = 1;
static bool s_autodim = true, s_usb = false;

int  settings_get_brightness(void) { return s_bright; }
void settings_set_brightness(int v) { s_bright = v; }
bool settings_get_autodim(void) { return s_autodim; }
void settings_set_autodim(bool v) { s_autodim = v; }
int  settings_get_autodim_timeout(void) { return s_dimt; }
void settings_set_autodim_timeout(int v) { s_dimt = v; }
/* SET goes through display_ctl now; in lssim it is the same fake. */
int  display_ctl_get_user(void) { return s_bright; }
void display_ctl_set_user(int v) { s_bright = v; }
void display_ctl_preview_user(int v) { s_bright = v; }
void display_ctl_set_off(bool off) { (void)off; }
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
static int s_ble_boot = -1;
static bool s_wifi_boot = true;
bool settings_get_ble_at_boot(void) { return s_ble_boot < 0 ? !getenv("LSSIM_BT_OFF") : s_ble_boot; }
void settings_set_ble_at_boot(bool v)  { s_ble_boot = v; }
bool settings_get_wifi_at_boot(void) { return s_wifi_boot; }
void settings_set_wifi_at_boot(bool v) { s_wifi_boot = v; }
/* LR FRONT END: ON-CHIP, WIDE I/Q and the waterfall's span view, RAM only here. */
static bool s_lr_wide, s_lr_span, s_lr_chip = true;
bool settings_get_lr_chip(void) { return s_lr_chip; }
bool settings_set_lr_chip(bool v) { s_lr_chip = v; return true; }
bool settings_get_lr_wide(void) { return s_lr_wide; }
bool settings_set_lr_wide(bool v) { s_lr_wide = v; return true; }
bool settings_get_lr_span(void) { return s_lr_span; }
bool settings_set_lr_span(bool v) { s_lr_span = v; return true; }
/* Notification sound choice, for the simulator's Settings > Sound page. */
static int s_notify_sound;
static const char *const s_notify_names[] = { "ALERT", "RADIO KEY", "ROGER", "CHIRP", "OFF" };
const char *const *settings_notification_sound_names(int *count, int *current)
{
    if (count) *count = 5;
    if (current) *current = s_notify_sound;
    return s_notify_names;
}
bool settings_cycle_notification_sound(void) { s_notify_sound = (s_notify_sound + 1) % 5; return true; }
bool snd_alert_start(void) { return true; }
bool settings_get_alert_ring(void) { return s_alert_ring; }
void settings_set_alert_ring(bool v) { s_alert_ring = v; }
static bool s_auto_rotate = true;
bool settings_get_auto_rotate(void) { return s_auto_rotate; }

uint32_t settings_get_rec(const char *name, uint32_t deflt);
void settings_set_rec(const char *name, uint32_t value);
static uint32_t s_rec_wd_units = 2;   /* host: only WARDRIVE's units are kept */
/* METERS' two: LSSIM_REC="mtr_eu=1,mtr_wm=0" is what an earlier run saved,
   and with it set each save is printed. */
uint32_t settings_get_rec(const char *name, uint32_t deflt)
{
    if (name && !strcmp(name, "wd_units") && s_rec_wd_units != 2) return s_rec_wd_units;
    const char *at = getenv("LSSIM_REC");
    const size_t n = name ? strlen(name) : 0;
    for (; at && n; at = strchr(at, ',') ? strchr(at, ',') + 1 : NULL)
        if (!strncmp(at, name, n) && at[n] == '=') return (uint32_t)strtoul(at + n + 1, NULL, 10);
    return deflt;
}
void settings_set_rec(const char *name, uint32_t value)
{
    if (name && !strcmp(name, "wd_units")) s_rec_wd_units = value;
    if (name && getenv("LSSIM_REC")) printf("saved %s=%lu\n", name, (unsigned long)value);
}
void settings_set_auto_rotate(bool v) { s_auto_rotate = v; }
bool settings_get_alert_vibe(void) { return s_alert_vibe; }
/* Sub-GHz display preferences. Real state, because the screen reads them
   back to draw the option lists with the current choice marked. */
static int s_sg_style, s_sg_colour;
int  settings_get_subghz_style(void) { return !s_sg_style && getenv("LSSIM_SUBGHZ_STYLE") ? atoi(getenv("LSSIM_SUBGHZ_STYLE")) : s_sg_style; }
void settings_set_subghz_style(int v) { s_sg_style = v; }
static int s_compass_opt;
int  settings_get_compass_options(void) { return s_compass_opt; }
bool settings_get_last_fix(float *lat, float *lon) { (void)lat; (void)lon; return false; }
bool settings_set_last_fix(float lat, float lon) { (void)lat; (void)lon; return false; }
bool settings_get_df_offset(int s, int m, float *d) { (void)s; (void)m; (void)d; return false; }
void settings_set_df_offset(int s, int m, float d) { (void)s; (void)m; (void)d; }
bool settings_get_df_pattern(int s, int8_t p[36], uint16_t *c) { (void)s; (void)p; (void)c; return false; }
void settings_set_df_pattern(int s, const int8_t p[36], uint16_t c) { (void)s; (void)p; (void)c; }
int  settings_get_df_option(int id, int f) { (void)id; return f; }
void settings_set_df_option(int id, int v) { (void)id; (void)v; }
int  settings_get_df_channels(int s, uint32_t *hz, int m) { (void)s; (void)hz; (void)m; return 0; }
void settings_set_df_channels(int s, const uint32_t *hz, int n) { (void)s; (void)hz; (void)n; }
void settings_set_compass_options(int v) { s_compass_opt = v; }
static uint32_t s_tv_a, s_tv_b, s_tv_f;
bool settings_get_tv(uint32_t *a, uint32_t *b, uint32_t *f) { *a = s_tv_a; *b = s_tv_b; *f = s_tv_f; return s_tv_a || s_tv_b; }
void settings_set_tv(uint32_t a, uint32_t b, uint32_t f) { s_tv_a = a; s_tv_b = b; s_tv_f = f; }
static uint32_t s_map_layers;
static bool s_map_layers_set;
uint32_t settings_get_map_layers(uint32_t fallback) { return s_map_layers_set ? s_map_layers : fallback; }
void settings_set_map_layers(uint32_t v) { s_map_layers = v; s_map_layers_set = true; }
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
/* SET's Daylight row stores as well as applies; -D turns it on. */
static bool s_daylight;
bool settings_get_daylight(void) { return s_daylight; }
void settings_set_daylight(bool v) { s_daylight = v; }

/* The same place again - the GPS fix below already puts the radar's live
   centre there, so the saved-home fallback agreeing is what makes -e (no
   fix) and the ordinary case draw the same picture instead of two
   unrelated ones. */
static float s_home_lat=40.9047f, s_home_lon=-73.7567f;
/* LSSIM_HOME=lat,lon moves the saved home; LSSIM_MAP_SAVED=lat,lon,zoom is
   the view MAP was left at before this "boot". */
#include "core/ls_map_view.h"
static uint64_t s_map_view; static bool s_map_view_env;
bool settings_get_map_view(double *lat, double *lon, int *zoom)
{
    const char *e = getenv("LSSIM_MAP_SAVED"); double a, b; int z;
    if (!s_map_view_env && e && sscanf(e, "%lf,%lf,%d", &a, &b, &z) == 3) s_map_view = ls_map_view_pack(a, b, z);
    s_map_view_env = true;
    return ls_map_view_unpack(s_map_view, lat, lon, zoom);
}
void settings_set_map_view(double lat, double lon, int zoom)
{
    s_map_view_env = true; s_map_view = ls_map_view_pack(lat, lon, zoom);
    if (getenv("LSSIM_MAP_START")) printf("lssim: map view saved %.5f,%.5f z%d\n", lat, lon, zoom);
}
bool settings_get_home(float *lat, float *lon)
{
    const char *e = getenv("LSSIM_HOME"); static bool read;
    if (e && !strcmp(e, "none")) return false;
    if (!read && e) sscanf(e, "%f,%f", &s_home_lat, &s_home_lon);
    read = true;
    if(lat)*lat=s_home_lat;
    if(lon)*lon=s_home_lon;
    return true;
}
bool settings_set_home(float lat,float lon) {s_home_lat=lat;s_home_lon=lon;s_map_view=0;s_map_view_env=true;return true;}


/* No theme accessors here: lssim links ls_tui.c for real, so the board's own
   ones are present. The tests fake them because they do not link the
   blitter; this does. */

/* ----------------------------------------------------------------- rec -- */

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

/* The capture screen charts these over time, so a fixture that
   returns one number forever draws two flat lines and proves nothing about
   a chart. This is a band with a remote being keyed in it: a floor that
   wanders, bursts well over the trigger at a steady interval, and a write
   rate that follows the bursts because that is when bytes are produced. */
bool rec_get_autosave(void) { return true; }
bool rec_save_busy(void) { return false; }
void rec_get_hub_status(rec_hub_status_t *out)
{
    if (!out) return;
    static uint32_t t;
    t++;

    const int phase = (int)(t % 200);
    const bool burst = (phase < 26);

    s_rec.mag_now = 180 + (int)((t * 37) % 90);        /* floor, textured */
    if (burst) s_rec.mag_now = 700 + (int)((t * 53) % 260);
    s_rec.bytes_sec = burst ? 38000u + (t * 311u) % 9000u : 0u;
    s_rec.edges = burst ? 40 + (int)((t * 7) % 22) : 0;
    s_rec.phase = burst ? REC_CAPTURING : REC_ARMED;

    *out = s_rec;
}
uint64_t rec_dir_free_bytes(void) { return 29ull * 1024 * 1024 * 1024; }
/* LSSIM_REC_DIR points SAVED and RECORD RAW at a folder of .sub files. */
const char *rec_dir(void) { const char *d = getenv("LSSIM_REC_DIR"); return d && *d ? d : "/sdcard/rec"; }
bool rec_active(void) { return s_rec_armed; }
void rec_arm(void) { s_rec_armed = true; }
void rec_arm_request(void) { s_rec_armed = true; }
void rec_disarm(void) { s_rec_armed = false; }
void rec_disarm_only(void) { s_rec_armed = false; }

/* ------------------------------------------------------------- radios -- */

static float s_scan_db[FM_SCAN_BINS_MAX];
fm_state_t FM = { .scan_db = s_scan_db };
p25_state_t P25;
scan_state_t SCAN;
uint32_t s_tune_freq_hz = 851012500u;

int audio_volume_get(void) { return s_vol; }
void audio_volume_set(int v) { s_vol = v; }
void audio_volume_preview(int v) { s_vol = v; }
static bool s_muted;
bool audio_is_muted(void) { return s_muted; }
void audio_toggle_mute(void) { s_muted = !s_muted; }
void audio_mute_set(bool m) { s_muted = m; }
/* The desk's theme and wallpaper: kept for the run, as NVS would keep them. */
static int s_desk_theme = -1;
static uint32_t s_desk_wp;
int settings_get_desk_theme(void) { return s_desk_theme; }
void settings_set_desk_theme(int t) { s_desk_theme = t; }
uint32_t settings_get_desk_wallpaper(void) { return s_desk_wp; }
void settings_set_desk_wallpaper(uint32_t id) { s_desk_wp = id; }
static uint32_t s_desk_words[24];
uint32_t settings_get_desk_word(int s) { return s >= 0 && s < 24 ? s_desk_words[s] : 0; }
void settings_set_desk_word(int s, uint32_t v) { if (s >= 0 && s < 24) s_desk_words[s] = v; }
static uint32_t s_freqs_view;
uint32_t settings_get_freqs_view(void) { return s_freqs_view; }
void settings_set_freqs_view(uint32_t v) { s_freqs_view = v; }

/* No perf_history_good here either: perf.c is linked for real, so the
   sparkline on ADSB is fed by the same ring the board fills. */

void p25_get_receiver_status(ls_iq_control_status_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
        out->receiver_streaming = P25.iq_bytes_sec > 0;
        out->effective_center_known = true;
        out->tune_state = LS_IQ_RESULT_EFFECTIVE;
        out->effective_center_hz = s_tune_freq_hz;
    }
}
/* ls_wf_source asks FM's receiver whether it is streaming before it
   treats FM as a spectrum. Streaming, like P25 above, because the simulator
   draws the busy branch; the fixture's FM is in LISTEN, so it still is not
   a sweep and AUTO still picks P25. */
static uint32_t pan_hz, pan_dial;
void fm_get_receiver_status(ls_iq_control_status_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
        out->receiver_streaming = FM.iq_bytes_sec > 0;
        out->effective_center_known = true;
        out->tune_state = LS_IQ_RESULT_EFFECTIVE;
        out->effective_center_hz = pan_hz && pan_dial==FM.freq_hz ? pan_hz : FM.freq_hz;
    }
}
void p25_request_gain(int tenths) { P25.rtl_gain_tenths = tenths; }
/* The board persists this to NVS as well; there is none here, so the pair
   collapses back to the request. lakeshark_p25_gain_tenths is already
   provided by lssim_p25_settings.c. */
void lakeshark_p25_set_gain(int tenths) { p25_request_gain(tenths); }
static uint8_t s_lr_gain;
uint8_t p25_lr_gain_step(void) { return s_lr_gain; }
void p25_lr_choose_gain(uint8_t step) { s_lr_gain = step > 13 ? 13 : step; }
bool p25_running(void) { return true; }

static uint32_t sim_applied_hz;
bool lakeshark_fm_set_freq(uint32_t hz)
{
    if (hz < 500000 || (FM.mode == FM_MODE_AIS && hz != FM.freq_hz)) return false;
    FM.freq_hz = sim_applied_hz = hz;
    return true;
}
void lssim_print_receiver(void)
{
    extern bool lakeshark_fm_frequency_locked(void);
    ls_iq_control_status_t st;
    fm_get_receiver_status(&st);
    printf("FM dial=%u applied=%u effective=%u locked=%u\n", (unsigned)FM.freq_hz,
           (unsigned)sim_applied_hz, (unsigned)st.effective_center_hz, lakeshark_fm_frequency_locked());
}
static bool s_fm_frequency_locked;
static uint32_t s_fm_frequency_lock_hz;
void lakeshark_fm_frequency_lock(bool on)
{
    s_fm_frequency_locked = on;
    s_fm_frequency_lock_hz = on ? FM.freq_hz : 0;
}
bool lakeshark_fm_frequency_locked(void) { return s_fm_frequency_locked; }
uint32_t lakeshark_fm_frequency_lock_hz(void) { return s_fm_frequency_lock_hz; }
/* what the keypad seeds itself from. */
uint32_t lakeshark_fm_get_freq(void) { return FM.freq_hz; }
uint32_t lakeshark_p25_get_freq(void) { return s_tune_freq_hz; }
void lakeshark_fm_set_mode(int mode) { FM.mode = (fm_mode_t)mode; }
/* The receiver's mode list, as app_fm.c maps it: the frequency stays. */
#include "apps/fm/fm_hf.h"
void lakeshark_fm_set_rx(int rx)
{
    if (rx < 0 || rx >= FM_RX_COUNT) return;
    if (fm_rx_demod(rx) >= 0) fm_hf_set_demod(fm_rx_demod(rx));
    FM.mode = rx == FM_RX_NFM ? FM_MODE_LISTEN : rx == FM_RX_WFM ? FM_MODE_WFM : FM_MODE_AM;
    FM.hf_active = FM.mode == FM_MODE_AM;
}
int lakeshark_fm_rx(void)
{
    if (FM.mode == FM_MODE_LISTEN) return FM_RX_NFM;
    if (FM.mode == FM_MODE_WFM) return FM_RX_WFM;
    if (FM.mode == FM_MODE_AM) return fm_rx_of_demod(fm_hf_get()->demod);
    return -1;
}
/* A band preset sets the range and restarts the sweep. The simulator
   has no sweep to restart, so the range is the whole of what it models - and
   that is the part the FALLS band list actually renders. */
void lakeshark_fm_scan_restart(void) { }

/* The track recorder, faked as OFF and empty - which is the state a
   simulator honestly has: no receiver, no card, nothing recorded. The GPS
   screen's TRACK control renders from these, and a fixture that claimed to
   be recording would mean the not-recording layout was the one nobody could
   look at. */
bool lssim_gps_recording(void);
bool ls_track_rec_running(void) { return lssim_gps_recording(); }   /* LSSIM_GPS_REC */
esp_err_t ls_track_rec_error(void) { return ESP_OK; }
int  ls_track_points(void) { return lssim_gps_recording() ? 214 : 0; }
esp_err_t ls_track_rec_start(void) { return -1; }
void ls_track_rec_stop(void) { }
int  lakeshark_fm_get_mode(void) { return (int)FM.mode; }
void lakeshark_fm_set_gain(int tenths) { FM.gain_tenths = tenths; }
void lakeshark_fm_set_gain_live(int tenths) { FM.gain_tenths = tenths; }
int  lakeshark_fm_gain_tenths(void) { return FM.gain_tenths; }
void lakeshark_fm_set_squelch(int v) { FM.squelch_tenths = v; }
int  lakeshark_fm_squelch_get(void) { return FM.squelch_tenths; }
void lakeshark_fm_set_baud(int baud)
{
    if (baud == 0) FM.pocsag_auto = true;
    else { FM.pocsag_auto = false; FM.pocsag_baud = baud; }
}
int  lakeshark_fm_get_baud(void) { return FM.pocsag_baud; }
void lakeshark_fm_pager_voice(bool on) { FM.pager_voice = on; }

/* FM's RX HEAD as the RADIO screen sees it: the real plugins for the mode,
   attached once per preset (nothing here feeds them). */
#include "ls_rx_head.h"
#include "rx_pocsag.h"
#include "rx_voice.h"
#include "rx_panels/rx_exp.h"
const struct ls_rx_head *lakeshark_fm_rx_head(void)
{
    static ls_rx_head_t h;
    static int mode = -1; static bool voice;
    if (mode != (int)FM.mode || voice != FM.pager_voice) {
        char why[48];
        mode = (int)FM.mode; voice = FM.pager_voice;
        ls_rx_head_detach_all(&h);
        const ls_rx_stream_t s = { .center_hz = FM.freq_hz, .front = LS_RX_FRONT_NFM,
            .inputs = LS_RX_IQ_S16 | LS_RX_DISC | LS_RX_PCM16 };
        ls_rx_head_init(&h, &s);
        /* LSSIM_RX_EXP=<id>: an EXPERIMENT through the adapter instead. */
        static ls_rx_plugin_t exp_plugin;
        if (getenv("LSSIM_RX_EXP")) ls_exp_register_builtin();
        const ls_experiment_t *e = getenv("LSSIM_RX_EXP") ? ls_exp_find(getenv("LSSIM_RX_EXP")) : NULL;
        if (e) {
            ls_rx_plugin_from_exp(&exp_plugin, e);
            ls_rx_head_attach(&h, &exp_plugin, why, sizeof(why));
            return &h;
        }
        if (mode == FM_MODE_LISTEN || (mode == FM_MODE_POCSAG && voice))
            ls_rx_head_attach(&h, &rx_voice, why, sizeof(why));
        if (mode == FM_MODE_POCSAG) ls_rx_head_attach(&h, &rx_pocsag, why, sizeof(why));
    }
    return &h;
}

/* --------------------------------------------------------------- gps ---- */

/* A fix, because the no-fix layout is three fields and a sentence and the
   one worth looking at is the full one. The map archive's own place - the same
   place the map fixture covers, so the two screens agree about where this
   imaginary radio is. */
static ls_gps_state_t s_gps = {
    .alive = true,
    .fix = true,
    .quality = 1,
    .sats_used = 9,
    .sats_visible = 14,
    /* The twelve below with a C/N0. */
    .sats_tracked = 12,
    .tracked_by_sys = { [LS_GPS_SYS_GPS] = 12 },
    .cn0_best = 44,
    .cn0_top4 = 40,
    .antenna = LS_GPS_ANT_OK,
    .lat_deg = 40.90470,
    .lon_deg = -73.75670,
    .alt_m = 132.0f,
    .hdop = 1.2f,
    .speed_kts = 3.4f,
    .course_deg = 271.0f,
    .hour = 21, .minute = 43, .second = 35,
    .day = 9, .month = 9, .year = 2026,
    .bytes = 184320,
    .sentences = 2044,
    .checksum_errors = 0,
    /* A fix has a first fix: 38 s after the reader started. */
    .first_fix_us = 38000000,
    /* The satellites themselves, which this fixture never had. */

    .sat_count = 14,
    .sats = {
        {  2, 71, 156, 44, true,  LS_GPS_SYS_GPS },   /* high and strong, nearly overhead */
        {  5, 54,  92, 41, true,  LS_GPS_SYS_GPS },
        {  9, 47, 243, 38, true,  LS_GPS_SYS_GPS },
        { 12, 39,  47, 35, true,  LS_GPS_SYS_GPS },
        { 15, 33, 301, 33, true,  LS_GPS_SYS_GPS },
        { 18, 28, 128, 30, true,  LS_GPS_SYS_GPS },
        { 21, 22, 205, 26, true,  LS_GPS_SYS_GPS },
        { 24, 17, 274, 22, true,  LS_GPS_SYS_GPS },
        { 29, 11,  63, 19, true,  LS_GPS_SYS_GPS },   /* ninth: the last one in the fix   */
        { 31,  9, 349, 14, false, LS_GPS_SYS_GPS },   /* low in the north, weak           */
        {  7,  6,   8, 11, false, LS_GPS_SYS_GPS },
        { 13,  4, 337,  0, false, LS_GPS_SYS_GPS },   /* seen, not tracked                */
        { 25, 15, 172,  0, false, LS_GPS_SYS_GPS },
        { 30, 62, 218, 29, false, LS_GPS_SYS_GPS },   /* high but not in the solution     */
    },
};

bool lssim_gps_walk(ls_gps_state_t *out);
bool lssim_gps_recording(void);
void ls_gps_get(ls_gps_state_t *out) {
    if(!out) return;
    /* LSSIM_GPS_WALK: sentences through the real parser instead (lssim_gps.c). */
    if(lssim_gps_walk(out)) return;
    *out=s_gps;
    if(getenv("LSSIM_SWEEP_NO_GPS")) out->fix=false;
    if(getenv("LSSIM_BARE")) { out->fix=out->alive=false; out->last_sentence_us=0; out->sats_used=out->sats_visible=out->sats_tracked=out->sat_count=out->cn0_best=0; }   /* an empty GPS socket */
    /* LSSIM_GPS_AT=lat,lon: stand somewhere else, for what is near. */
    if(getenv("LSSIM_HOME") && !strcmp(getenv("LSSIM_HOME"),"none")) out->fix = false;
    if(getenv("LSSIM_GPS_AT")) sscanf(getenv("LSSIM_GPS_AT"), "%lf,%lf", &out->lat_deg, &out->lon_deg);
    /* The live simulator fixture emits a fresh fix; -e remains unavailable. */
    if(out->alive) out->last_sentence_us=out->last_gsv_us=esp_timer_get_time();
    if(out->fix) out->last_fix_us=esp_timer_get_time();
    if(out->fix) out->last_fix_us=esp_timer_get_time();
}

bool ls_imu_present(void) { return true; }
ls_imu_pose_t ls_imu_pose(void) { return LS_IMU_LEFT; }

bool ls_imu_read(ls_imu_sample_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->ax = -0.98f; out->ay = 0.04f; out->az = -0.06f;
    out->gx = 0.3f;   out->gy = -0.2f; out->gz = 0.1f;
    out->mx = 18.0f;  out->my = -31.0f; out->mz = -44.0f;
    out->mag_valid = true;
    out->temp_c = 34.5f;
    return true;
}

float ls_imu_heading(void) { return 119.0f; }
/* ls_gauge_get is in bench/shims/tui_hw_stubs.c, which every one of
   these links - and it already answers "no gauge", which is the branch
   worth rendering. */

/* Powered is its own state here too, and the fake has to keep it
   separately or it cannot reproduce the case the real driver had: a
   receiver that is running and not yet talking. Seeded true because the
   simulator's GPS screen is drawn with a fix. */
static bool s_gps_running = true;
bool ls_gps_running(void) { return s_gps_running; }
bool ls_gps_factory_reset(void) { return s_gps_running; }

/* The antenna select, for the simulator. Internal until switched,
   which is what the board comes up as. */
static bool s_ant_ext_hw;
esp_err_t ls_board_hw_antenna_external(bool ext) { s_ant_ext_hw = ext; return ESP_OK; }
esp_err_t ls_board_hw_antenna_confirm_external(void) { s_ant_ext_hw = true; return ESP_OK; }
bool ls_board_hw_antenna_tx_allowed(void) { return true; }
esp_err_t ls_board_hw_antenna_tx_begin(void) { return ESP_OK; }
void ls_board_hw_antenna_tx_end(void) { }
static bool s_stub_mmcx_tx;
void ls_board_hw_antenna_set_mmcx_tx(bool tx) { s_stub_mmcx_tx = tx; }
bool ls_board_hw_antenna_mmcx_tx(void) { return s_stub_mmcx_tx; }
bool ls_board_hw_antenna_is_external(void) { return s_ant_ext_hw; }
static int s_ant_types[2]; static bool s_ant_auto_stub;
void ls_board_hw_antenna_set_types(int i, int e, bool a) { s_ant_types[0] = i; s_ant_types[1] = e; s_ant_auto_stub = a; }
uint32_t ls_board_hw_antenna_hz(void) { return 910525000u; }
int  ls_board_hw_antenna_type(int port) { return s_ant_types[port ? 1 : 0]; }
bool ls_board_hw_antenna_auto(void) { return s_ant_auto_stub; }
int  ls_board_hw_antenna_pick(uint32_t hz) { (void)hz; return -1; }
void ls_board_hw_antenna_follow(uint32_t hz) { (void)hz; }
void ls_board_hw_antenna_refollow(void) { }

esp_err_t ls_gps_start(void)
{
    s_gps_running = true;
    s_gps.alive = true;
    return 0;
}

void ls_gps_stop(void)
{
    s_gps_running = false;
    s_gps.alive = false;
}

/* --------------------------------------------------------------- seed --- */

#include "apps/fm/fm_hf.h"
static bool s_hf_seeded;
void lssim_seed_hf(const char *demod)
{
    int d = FM_HF_LSB;
    if (!demod || !fm_hf_demod_parse(demod, 7185000, &d)) d = FM_HF_LSB;
    static const uint32_t DIAL[FM_HF_DEMOD_COUNT] = { 9650000, 9650000, 14230000, 7185000,
                                                      10120000, 7185000 };
    fm_hf_settings_t h = *fm_hf_get();
    h.demod = (uint8_t)d;
    h.rit_hz = d == FM_HF_CW ? 0 : 120;
    h.nb = d == FM_HF_USB ? 1 : 0;
    fm_hf_load(&h);
    FM.mode = FM_MODE_AM;
    FM.freq_hz = DIAL[d];
    FM.squelch_tenths = 0;
    FM.squelch_open = true;
    FM.hf_active = true;
    FM.hf_level_db = -58.0f;
    FM.hf_gain_db = 44.0f;
    FM.iq_level = fm_hf_meter(FM.hf_level_db) * 0.1f;
    FM.iq_bytes_sec = 512000;
    s_hf_seeded = true;
}

void lssim_seed_state(void)
{
    memset(&FM, 0, sizeof(FM)); FM.scan_db = s_scan_db;
    FM.freq_hz = getenv("LSSIM_LAND_BAND") ? 151000000u : 162550000u;
    FM.gain_tenths = getenv("LSSIM_SAVED_GAIN") ? 120 : 280;
    FM.squelch_tenths = 12;
    FM.squelch_open = true;
    FM.iq_level = 0.42f;
    FM.iq_bytes_sec = 240000;
    FM.pocsag_sync = true;
    FM.pocsag_baud = 1200;
    FM.pocsag_lock_baud = 1200;
    FM.pocsag_pages = 12;
    FM.scan_bins = 128;
    FM.scan_sweeps = 4;
    /* The sweep range the receiver boots with (app_fm.c), which BAND used to
       name whatever the dial was on. */
    FM.scan_start_hz = 150000000u;
    FM.scan_stop_hz = 162000000u;

    memset(&P25, 0, sizeof(P25));
    P25.dsd_nac = 0x293;
    P25.dsd_nac_valid = true;
    P25.receive_state = P25_RX_CONTROL_LOCKED;
    P25.dsd_tg = 1041;
    P25.dsd_src = 220158;
    P25.dsd_has_sync = true;
    P25.iq_level = 0.61f;
    P25.iq_bytes_sec = 480000;
    P25.rtl_gain_tenths = getenv("LSSIM_SAVED_GAIN") ? 200 : 280;
    /* Keep the static fixture inside a decoded call. */
    P25.voice_active_until_us = esp_timer_get_time() + 5000000;
    snprintf(P25.dsd_modulation, sizeof(P25.dsd_modulation), "C4FM");
    /* LSSIM_P25=idle: a channel with nobody on it. LSSIM_P25_LOG=n: n calls
       that ended before the picture was taken. */
    const char *scene = getenv("LSSIM_P25");
    if (scene && !strcmp(scene, "idle")) {
        P25.dsd_tg = P25.dsd_src = 0;
        P25.dsd_has_sync = false;
        P25.voice_active_until_us = 0;
        P25.iq_level = 0.04f;
    }
    if (getenv("LSSIM_P25_LOG")) {
        static const struct { uint16_t tg; uint32_t unit; uint16_t s; uint8_t fl; } LOG[] = {
            { 1041, 220158, 14, 0 }, { 2051, 118420, 6, 0 }, { 1041, 220171, 31, 0 }, { 3307, 90417, 9, 1 },
            { 1043, 220004, 22, 0 }, { 2051, 118433, 4, 0 }, { 1041, 220158, 11, 0 }, { 4410, 700121, 47, 0 } };
        const int n = atoi(getenv("LSSIM_P25_LOG"));
        const int64_t now = esp_timer_get_time();
        for (int i = n - 1; i >= 0; i--)
            p25_call_log_add(&(p25_call_log_t){ .tg = LOG[i % 8].tg, .unit = LOG[i % 8].unit, .enc = LOG[i % 8].fl & 1,
                .ms = LOG[i % 8].s * 1000u + 7u * (uint32_t)i, .start_us = now - (20 + 47LL * i + (i % 3) * 11) * 1000000 });
    }
    /* Static layout fixtures, opt-in; the firmware screen uses live state. */
    const char *lr = getenv("LSSIM_P25_LR");
    if (lr) {
        ls_rsel_hw_t hw;
        ls_rsel_hw(&hw);
        hw.present[LS_RSEL_SDR_RTL] = false;
        hw.present[LS_RSEL_LORA] = hw.lora_lr20xx = true;
        hw.lora_name = "LR2021";
        hw.lora_caps |= LS_LORA_CAP_FSK_STREAM;
        extern void lssim_rsel_board(const ls_rsel_hw_t *hw);
        lssim_rsel_board(&hw);
        /* "wait": P25 on the LoRa chip while another task has it. */
        P25.lora_wait = !strcmp(lr, "wait");
        P25.lora_rx = !P25.lora_wait;
        P25.lr_iq_active = !strcmp(lr, "iq");
        ls_rsel_set(LS_RSEL_P25, LS_RSEL_LORA);
    }
    const char *split = getenv("LSSIM_P25_SPLIT");
    if (split) {
        P25.split_enabled = true;
        P25.split_active = strcmp(split, "fallback") != 0;
        P25.split_available = P25.split_active;
        P25.split_crc_percent = P25.split_active ? 80 : 0;
        P25.split_rfss = 1;
        P25.split_site = 2;
        P25.grant_on_traffic = P25.split_active;
        P25.grant_talkgroup = 42;
        P25.grant_freq_hz = 851200000;
        P25.dsd_tg = P25.split_active ? 42 : 0;
        P25.receive_state = P25.split_active ? P25_RX_AUDIO : P25_RX_CONTROL_SEARCH;
        P25.voice_active_until_us = P25.split_active ? esp_timer_get_time() + 5000000 : 0;
        s_tune_freq_hz = P25.split_active ? 851200000 : 851012500;
        snprintf(P25.split_reason, sizeof(P25.split_reason), "%s",
            P25.split_active ? "busy: lower/equal priority" : "LR unavailable/busy/out of range");
    }
}

/* -------------------------------------------------------------- tick ---- */

void lssim_tick_p25_calls(uint32_t frame);

/* What moves between frames.

   The POCSAG tape is built from deltas in the decoder's counters, so a
   fixture that sets them once draws an empty tape however busy the numbers
   look. This advances them the way a real pager channel does: mostly idle
   batches, an address and a message together when somebody is paged, and
   the occasional uncorrectable codeword because the signal is never
   perfect. */
void lssim_rid_fly(void);      /* lssim_field.c: LSSIM_RID_FLY */
void lssim_sweep_room(void);   /* lssim_sweep.c: LSSIM_SWEEP_ROOM */
void lssim_tick_state(void)
{
    lssim_rid_fly();
    lssim_sweep_room();
    /* LSSIM_PAGER=wait: a pager channel no page has come from yet. */
    if (getenv("LSSIM_PAGER") && !strcmp(getenv("LSSIM_PAGER"), "wait")) FM.page_count = 0;
    /* LSSIM_LEVEL=1: a channel with a burst every few seconds, for pictures. */
    if (getenv("LSSIM_LEVEL")) {
        const uint32_t t = (uint32_t)(esp_timer_get_time() / 250000);
        const bool on = (t * 7 + t / 31) % 37 < 9;
        const float wob = (float)((t * 1103515245u + 12345u) >> 16 & 255) / 255.0f;
        FM.noise = on ? 0.18f + 0.12f * wob : 0.82f + 0.12f * wob;
        FM.iq_level = on ? 0.055f + 0.02f * wob : 0.012f + 0.008f * wob;
    }
    static uint32_t t;
    t++;
    lssim_tick_p25_calls(t);
    void lssim_tick_talk(void);
    lssim_tick_talk();
    /* LSSIM_ADSB_RATE: messages a second, coming and going, for the strip. */
    if (getenv("LSSIM_ADSB_RATE"))
        for (int i = atoi(getenv("LSSIM_ADSB_RATE")) * (int)(60 + 30 * sin(t / 5.0) + t * 7 % 11) / 100, once = 1; i > 0; i--) {
            perf_count_msg_good();
            if (i == 1 && once) { extern void perf_sim_second(void); perf_sim_second(); once = 0; }
        }

    FM.pocsag_frames += 1;                       /* a batch a frame */
    if (t % 40 == 0) { FM.pocsag_addr += 1; FM.pocsag_msg += 3;
                       FM.pocsag_pages += 1; }
    if (t % 23 == 0)   FM.pocsag_cw_errs += 1;
}

/* -------------------------------------------------------------- mesh ---- */

/* The whole mesh fixture is in lssim_mesh.c: peers, events, messages, the
   radio settings, the channels and the scope. It outgrew a corner of this
   file the moment the MESH screen got pages. */

/* ---------------------------------------------------------- spectrum ----- */

#include "apps/p25/p25_spectrum.h"

static bool s_spec_on;
static uint32_t s_spec_seq;

/* Set by lssim -e. With it on the reader says "nothing published", which is
   what a board with no dongle says, and every screen takes its idle branch. */
static bool s_no_radio;

void lssim_set_empty(bool on)
{
    s_no_radio = on;
    if (on) {
        s_gps.fix = false;
        s_gps.sats_used = 0;
        /* A seeded stream would keep AUTO waiting for rows that -e disables. */
        const char *rtl = getenv("LSSIM_RTL");
        if (rtl && (!strcmp(rtl, "absent") || !strcmp(rtl, "gone")))
            P25.iq_bytes_sec = FM.iq_bytes_sec = 0;
    }
}

/* So the mesh fixture in lssim_mesh.c can honour -e as well. Same
   reason the GPS fix is cleared above: -e means the idle branches, and an
   idle branch nobody can render is one nobody checks. */
bool lssim_is_empty(void) { return s_no_radio != 0; }

void p25_spectrum_enable(bool on) { s_spec_on = on; }
static unsigned s_p25_zoom = 1;
static uint32_t s_p25_view;
bool p25_spectrum_zoom(unsigned factor, uint32_t view_hz) { s_p25_zoom = factor; s_p25_view = view_hz; return true; }
unsigned p25_spectrum_zoom_factor(void) { return s_p25_zoom; }
#include "apps/fm/fm_spectrum.h"
#include "lssim_wf_tone.h"
static bool s_fm_spec_on;
void fm_spectrum_enable(bool on) { s_fm_spec_on = on; }
/* The LSSIM_HF band is a formula in Hz, so it zooms as the IQ path would:
   a narrower span around the view, every bin computed for its own offset. */
static unsigned s_fm_zoom = 1;
static uint32_t s_fm_view;
bool fm_pan_request(uint32_t dial, int offset, bool moving)
{
    (void)moving;
    if (FM.mode==FM_MODE_SCAN || dial!=FM.freq_hz) return false;
    pan_hz = offset ? (uint32_t)((int64_t)dial+offset) : 0;
    pan_dial = dial;
    return true;
}
bool fm_spectrum_zoom(unsigned f, uint32_t hz)
{
    if (f != 1 && f != 2 && f != 4 && f != 8 && f != 16 && f != 32) return false;
    s_fm_zoom = f; s_fm_view = f > 1 ? hz : 0; return true;
}
unsigned fm_spectrum_zoom_factor(void) { return s_fm_zoom; }
/* LSSIM_HF: the radio sits 20 kHz above the dial as app_fm.c tunes it, and
   the band has a voice in the passband, a neighbour and a CW carrier. */
bool fm_spectrum_read(float *out, int n, uint32_t now,
                       fm_spectrum_snapshot_t *snap)
{
    if (!s_fm_spec_on || s_no_radio || !out || n < 1) return false;
    const uint32_t view = pan_dial==FM.freq_hz && pan_hz ? pan_hz : FM.freq_hz;
    if (lssim_tone_on()) return lssim_tone_fm_read(out, n, now, snap, view + (s_hf_seeded && view == FM.freq_hz ? 20000u : 0), s_fm_zoom, s_fm_view);
    if (s_hf_seeded) {
        const uint32_t hw = view==FM.freq_hz ? FM.freq_hz + 20000u : view;
        int64_t shift = s_fm_view ? (int64_t)s_fm_view - hw : 0;
        const int64_t reach = FM_RTL_RATE / 2 - FM_RTL_RATE / s_fm_zoom / 2;
        if (shift > reach || shift < -reach) shift = 0;
        const uint32_t centre = (uint32_t)(hw + shift), span = FM_RTL_RATE / s_fm_zoom;
        const double per = (double)span / n;
        static const double sig[][3] = { {-1800, 1600, 0.30}, {7000, 3000, 0.22},
                                         {-9000, 600, 0.35}, {15000, 2500, 0.12} };
        for (int i = 0; i < n; ++i) {
            const double off = (i - n / 2) * per + (double)hw-FM.freq_hz + (double)shift;   /* from the dial */
            float v = 0.30f + 0.02f * (float)((i * 37) % 5) / 4.0f;
            for (int k = 0; k < 4; ++k) {
                const double d = (off - sig[k][0]) / sig[k][1];
                if (d > -1.0 && d < 1.0) v += (float)(sig[k][2] * (1.0 - d * d));
            }
            out[i] = v;
        }
        *snap = (fm_spectrum_snapshot_t){centre, span, now, now / 100 + 1};
        return true;
    }
    /* LSSIM_BAND=1: a working channel plan on a real noise floor - the tuned
       carrier with speech on it, a steady neighbour, one that keys up now and
       then and a weak one - so the scope and its history have something to say. */
    if (getenv("LSSIM_BAND")) {
        const double per = (double)FM_RTL_RATE / s_fm_zoom / n;
        const uint32_t seq = now / 30 + 1;
        const bool key = (seq / 45) % 3 == 1;
        const double sig[][3] = { {0, 5200 + 2600 * ((seq * 7) % 5) / 4.0, 0.52}, {-62500, 5200, 0.33},
                                  {50000, 6200, key ? 0.42 : 0.0}, {87500, 4200, 0.15} };
        uint32_t r = seq * 2654435761u;
        for (int i = 0; i < n; ++i) {
            const double off = (i - n / 2) * per + (double)view-FM.freq_hz;
            r = r * 1664525u + 1013904223u;
            float v = 0.22f + 0.055f * (float)(r >> 24) / 255.0f;
            for (int k = 0; k < 4; ++k) {
                const double d = (off - sig[k][0]) / sig[k][1];
                if (d > -1.0 && d < 1.0) v += (float)(sig[k][2] * (1.0 - d * d * d * d));
            }
            out[i] = v;
        }
        *snap = (fm_spectrum_snapshot_t){view, FM_RTL_RATE/s_fm_zoom, now, seq};
        return true;
    }
    /* A made-up band that stays put when the dial moves: a noise floor, the
       station on the dial, and others 25 kHz apart that come and go. */
    {
        int64_t shift = s_fm_view && view==FM.freq_hz ? (int64_t)s_fm_view - FM.freq_hz : 0;
        const int64_t reach = FM_RTL_RATE / 2 - FM_RTL_RATE / s_fm_zoom / 2;
        if (shift > reach || shift < -reach) shift = 0;
        const uint32_t centre = (uint32_t)(view + shift), span = FM_RTL_RATE / s_fm_zoom;
        const double per = (double)span / n, wide = FM.mode == FM_MODE_WFM ? 90000 : 5500;
        for (int i = 0; i < n; ++i) {
            const double hz = centre + (i - n / 2) * per;
            const uint32_t r = ((uint32_t)(hz / per) * 2654435761u ^ (now / 100) * 40503u) >> 7;
            float v = 0.15f + 0.05f * (float)(r % 97) / 97.0f;
            const double off = fabs(hz - FM.freq_hz) / wide;
            if (off < 1.0) v += (float)(0.62 * (1.0 - off * off) * (0.85 + 0.15 * (double)((r >> 9) % 64) / 64.0));
            const uint32_t ch = (uint32_t)(hz / 25000.0 + 0.5), h = ch * 2246822519u;
            const double d = fabs(hz - ch * 25000.0) / 4200.0;
            if (wide < 9000 && h % 5 < 2 && d < 1.0 && ((now / 1000 + (h >> 8)) % 23) < 6 + (h >> 16) % 14)
                v += (float)((0.16 + 0.05 * (double)((h >> 20) % 6)) * (1.0 - d * d));
            out[i] = v > 1.0f ? 1.0f : v;
        }
        *snap = (fm_spectrum_snapshot_t){centre, span, now, now / 100 + 1};
        return true;
    }
}
bool p25_spectrum_enabled(void) { return s_spec_on; }
void p25_spectrum_invalidate(void) { s_spec_seq = 0; }
void p25_spectrum_init(void) { s_spec_seq = 0; }

/* A bump: 1.0 at the middle, falling to zero `half` bins away. */
static float peak_at(int i, int centre, int half, float amp)
{
    int d = i - centre;
    if (d < 0) d = -d;
    if (d >= half) return 0.0f;
    const float t = 1.0f - (float)d / (float)half;
    return amp * t * t;
}

bool p25_spectrum_read(float *out, int n, uint32_t now_ms, uint32_t max_age_ms,
                       p25_spectrum_snapshot_t *snap)
{
    (void)max_age_ms;
    if (!out || n <= 0 || s_no_radio) return false;
    if (lssim_tone_on()) return lssim_tone_p25_read(out, n, now_ms, max_age_ms, snap, s_tune_freq_hz ? s_tune_freq_hz : 851012500u, s_p25_zoom, s_p25_view);

    s_spec_seq++;
    const int mid = n / 2;

    for (int x = 0; x < n; x++) {
        const int i = mid + (x - mid) / (int)s_p25_zoom;

        const float a = (float)((i * 7) % 23) / 23.0f;
        const float b = (float)((i * 3 + s_spec_seq / 7) % 11) / 11.0f;
        float v = 0.05f + 0.035f * a + 0.02f * b;

        v += peak_at(i, mid, n / 40 + 2, 0.74f);                /* control  */
        v += peak_at(i, mid - n / 5, n / 30 + 2, 0.42f);        /* neighbour */
        v += peak_at(i, mid + n / 4, n / 24 + 2, 0.31f);
        /* One that fades in and out, so the history has a shape down it. */
        v += peak_at(i, mid + n / 9, n / 50 + 1,
                     0.36f * (float)((s_spec_seq / 3) % 5) / 4.0f);

        out[x] = (v > 1.0f) ? 1.0f : v;
    }

    if (snap) {
        memset(snap, 0, sizeof(*snap));
        snap->center_hz = 851012500u;
        snap->span_hz   = 240000u / s_p25_zoom;
        snap->filter_hz = 0;
        snap->captured_ms = now_ms;
        snap->sequence = s_spec_seq;
        snap->fft_bins = P25_SPECTRUM_BINS;
        snap->blocks_per_fft = P25_SPECTRUM_BLOCK_STRIDE;
        snap->following_voice = false;
    }
    return true;
}

/* --------------------------------------------------------- touch stats -- */

/* ls_tui_touch.c owns the digitiser and the debounce, neither of which has a
   meaning here. DIAG reads these to tell a controller that is answering from
   one that is not, so the numbers say "answering, and somebody has tapped". */
void ls_tui_touch_stats(uint32_t *reads, uint32_t *taps,
                        int *last_col, int *last_row)
{
    if (reads)    *reads = 4211;
    if (taps)     *taps = 17;
    if (last_col) *last_col = 22;
    if (last_row) *last_row = 31;
}

/* The P25 tuner. One line, and the only thing ls_action_builtin wants from a
   receiver this machine does not have. */
void lakeshark_p25_set_freq(uint32_t hz) { s_tune_freq_hz = hz; }

/* No programmed profile in the simulator, which is the first-run
   state on a board too: p25_program_session() returns NULL until one has
   been read. Rendering THAT is the point - the band list has an empty case
   with a sentence in it, and this is how it gets drawn without a card. */
const p25_program_t *p25_program_session(void) { return 0; }
bool p25_program_step_control_now(int delta) { (void)delta; return false; }
bool p25_program_request_reload_path(const char *path)
{ (void)path; return false; }
int p25_program_last_auto(int set) { return set < 0 ? 1 : set; }

/* perf.c publishes a heartbeat onto the event bus, which is a task and a
   queue and nothing a still image needs. */
void event_bus_publish_heartbeat(const void *hb) { (void)hb; }

/* shim_impl.c gates its logging on this, and the test runner that normally
   defines it carries a main() this tool has its own version of. Off: a
   simulator that printed every ESP_LOG the screens make would bury the one
   line saying where the image went. */
int ls_shim_log_enabled = 0;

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

bool ls_track_last_time(uint32_t *seconds,bool *epoch) { (void)seconds;(void)epoch;return false; }

/* GPS options use the host fixture, without an SD card. */
bool ls_track_clear(void) { return false; }
int ls_track_export(const char *p,char *out,size_t n) { (void)p;(void)out;(void)n;return LS_TRACK_EXPORT_NO_LOG; }
void ls_track_get_rule(float *m,uint32_t *s) { if(m)*m=10; if(s)*s=30; }
void ls_track_set_rule(float m,uint32_t s) { (void)m;(void)s; }
const char *ls_gps_antenna_name(uint8_t a) { return a==LS_GPS_ANT_OK?"OK":a==LS_GPS_ANT_OPEN?"OPEN":a==LS_GPS_ANT_SHORT?"SHORT":"not reported"; }
const char *ls_gps_sys_name(uint8_t s) { static const char *names[]={"other","GPS","GLONASS","Galileo","BeiDou","QZSS"}; return s<LS_GPS_SYS_COUNT?names[s]:names[0]; }

bool ls_track_rec_requested(void) { return false; }

/* ------------------------------------------------------- P25 CALLS ----- */

/* The CALLS fixture: sixteen minutes of a small trunked system heard by the
   observed-talkgroup store, and a call on air. LSSIM_P25_CALLS picks the
   scene: "clear" (default), "enc" (an encrypted call, carrier only),
   "quiet" (the call ends after LSSIM_P25_QUIET_AT frames, default 40). */
#include "ls_slide.h"
#include "apps/p25/p25_tg_observed.h"
static const char *s_calls_scene;
void lssim_seed_p25_calls(void)
{
    s_calls_scene = getenv("LSSIM_P25_CALLS");
    if (!s_calls_scene) s_calls_scene = "clear";
    /* Over an hour in, so the store can hold an hour of history. */
    ls_shim_time_set(65LL * 60 * 1000000);
    const uint32_t now_ms = 65u * 60 * 1000;
    static const struct { uint16_t tg; const char *busy; } PLAN[] = {
        /* hits per minute, oldest first, as letters a=1 .. z=26 */
        { 1041, "..cf.b.ahk.cdgi." },
        { 2104, "b..c.ad...bc..fa" },
        { 2051, ".a..bb...a.cc..." },
        { 3301, "....a......b...." },
        { 2110, "a.b...c..a......" },
        { 4005, "...........a...." },
        { 5120, "a..............." },
    };
    p25_tg_observed_clear();
    for (unsigned i = 0; i < sizeof(PLAN) / sizeof(PLAN[0]); i++)
        for (int m = -43; m < 16; m++) {      /* the first forty minutes: the same marks in another order */
            const char c = m >= 0 ? PLAN[i].busy[m] : i > 4 || (m + 43) / 6 % 3 == (int)i % 3 ? '.' : PLAN[i].busy[(m + 60) * 5 % 16];
            if (c == '.') continue;
            /* Inside minute m, never past now: the store has no future. */
            const int hits = (c - 'a' + 1) * 6;
            const uint32_t t0 = now_ms - (uint32_t)(16 - m) * 60000u + 1000u;
            for (int k = 0; k < hits; k++)
                p25_tg_observed_record(851012500ULL + i * 250000ULL, 0x293, PLAN[i].tg,
                                       P25_TG_SEEN_LCW, t0 + (uint32_t)(k * 55000 / hits));
        }
    P25.receive_state = P25_RX_AUDIO;
    P25.grant_on_traffic = true;
    P25.grant_talkgroup = 1041;
    P25.grant_source = 220158;
    P25.grant_freq_hz = 851262500ULL;
    P25.dsd_tg = 1041;
    P25.dsd_src = 220158;
    P25.p25_enc_tg_count = 1;
    P25.p25_enc_tg[0].talkgroup = 2051;
    P25.p25_enc_tg[0].algid = 0x84;
    P25.p25_enc_tg[0].kid = 0x1d02;
    snprintf(P25.p25_lcw_alias, sizeof(P25.p25_lcw_alias), "ENGINE 7");
    P25.p25_lcw_alias_ready = 1;
    if (!strcmp(s_calls_scene, "enc")) {
        P25.receive_state = P25_RX_ENCRYPTED;
        P25.grant_talkgroup = 2051;
        P25.dsd_tg = 2051;
        P25.dsd_src = 1407730;
        P25.grant_source = 1407730;
        P25.p25_enc_muted = true;
        P25.p25_ess_valid = 1;
        P25.p25_algid = 0x84;
        P25.p25_kid = 0x1d02;
        P25.p25_lcw_alias_ready = 0;
    }
}
void lssim_tick_p25_calls(uint32_t frame)
{
    if (!s_calls_scene) return;
    const int64_t now = esp_timer_get_time();
    const char *at = getenv("LSSIM_P25_QUIET_AT");
    const uint32_t quiet = at ? (uint32_t)atoi(at) : 40;
    if (!strcmp(s_calls_scene, "quiet") && frame >= quiet) {
        P25.voice_active_until_us = 0;
        P25.receive_state = P25_RX_CONTROL_LOCKED;
        P25.grant_on_traffic = false;
        P25.voice_peak = 0;
        return;
    }
    /* The decoder logs the call's link control about every 180 ms. */
    if (frame % 2 == 0)
        p25_tg_observed_record(851262500ULL, 0x293, (uint16_t)P25.dsd_tg,
                               P25_TG_SEEN_LCW, (uint32_t)(now / 1000));
    if (!strcmp(s_calls_scene, "enc")) {
        /* No voice to hear: the carrier wanders a little about its level. */
        P25.voice_active_until_us = 0;
        P25.iq_level = 0.55f + 0.08f * (float)((frame * 7919u) % 13u) / 13.0f;
        return;
    }
    /* Speech: syllables of a few hundred milliseconds inside phrases, a
       breath between them, from a fixed pattern so a render repeats. */
    static const uint8_t PHRASE[] = { 2, 7, 9, 6, 8, 4, 0, 5, 9, 7, 3, 8, 6, 2, 0, 0,
                                      4, 8, 9, 5, 7, 6, 3, 0, 6, 9, 8, 4, 2, 0, 0, 0 };
    const uint8_t v = PHRASE[(frame / 2) % sizeof(PHRASE)];
    P25.voice_peak = (uint16_t)(v * v * 380u);
    P25.voice_active_until_us = now + 500000;
}

esp_err_t esp_vfs_fat_info(const char *path, uint64_t *total, uint64_t *free_bytes)
{
    (void)path;
    if (!ls_tui_is_square()) return ESP_FAIL;
    *total = 31914983424ull; *free_bytes = 13314398617ull;     /* the square board's 32 GB card */
    return ESP_OK;
}

#include "ls_rf_panel.h"
#include "radio/rx_gain.h"
#include "radio/hackrf_gain.h"
static int capture[4];
int *ls_find_gain(int radio) { return &capture[radio==LS_RSEL_SDR_HACKRF]; }
int *ls_drone_gain(void) { return &capture[2]; }
int *rec_catch_gain(void) { return &capture[3]; }
static int sim_gain[RX_GAIN_APPS];
int rx_lr_choice(int app) { return sim_gain[app]; }
void rx_lr_choose(int app, int step, bool save) { (void)save; sim_gain[app] = step; }
#include "../fixtures/gain.h"
