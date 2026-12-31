#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "adsb_source.h"
#include "uat_stream.h"


#include <stdbool.h>
#include <stddef.h>

#include "ls_gauge.h"
#include "ls_wf_source.h"
#include "ls_userapp.h"
#include "ls_field.h"
#include <string.h>

#ifdef LS_RECEIVER_DIAG_STUB
#include "receiver_diagnostics.h"
ls_receiver_diag_t ls_test_receiver_snapshot;
bool ls_test_receiver_snapshot_ok;
unsigned ls_test_receiver_snapshot_calls;
bool lakeshark_receiver_snapshot(ls_receiver_diag_t *out)
{
    ++ls_test_receiver_snapshot_calls;
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (ls_test_receiver_snapshot_ok) *out = ls_test_receiver_snapshot;
    return ls_test_receiver_snapshot_ok;
}
static ls_receiver_trial_t s_test_trial;
bool lakeshark_receiver_trial_action(const char *action)
{
    if (!strcmp(action,"reset")) memset(&s_test_trial,0,sizeof(s_test_trial));
    else if (!strcmp(action,"baseline")) {
        if (!ls_test_receiver_snapshot_ok) return false;
        ls_receiver_trial_baseline(&s_test_trial,&ls_test_receiver_snapshot);
    } else if (!strcmp(action,"compare")) {
        if (!s_test_trial.baseline_set || !ls_test_receiver_snapshot_ok) return false;
        ls_receiver_trial_compare(&s_test_trial,&ls_test_receiver_snapshot,
                                  ls_test_receiver_snapshot.captured_us);
    } else if (strcmp(action,"status")) return false;
    return true;
}
bool lakeshark_receiver_trial_snapshot(ls_receiver_trial_t *out)
{
    if (!out) return false;
    *out=s_test_trial; return true;
}
#endif

/* DRONES needs a position even in router tests without a field worker.
 * These targets use an explicitly invalid fix; real provider builds omit it. */

#ifdef LS_FIELD_SAMPLE_STUB
void ls_field_sample_snapshot(ls_field_sample_t *out)
{
    if(out) memset(out,0,sizeof(*out));
}
#endif

/* Benches that link the waterfall without ls_tui.c: no image cells, so it
   draws its history in cells and never asks for a theme. */
#if defined(LS_TUI_IMAGE_STUB) || defined(LS_TUI_THEME_STUB)
#include "ls_theme.h"
bool ls_tui_has_images(void) { return false; }
const ls_tui_theme_t *ls_tui_active_theme(void) { return NULL; }
#endif
#ifdef LS_TUI_IMAGE_STUB
#include "ls_tui.h"
void ls_tui_image(tui_rect cells, const uint16_t *src, int w, int h, uint32_t serial) { (void)cells; (void)src; (void)w; (void)h; (void)serial; }
bool ls_tui_image_now(tui_rect *cells, const uint16_t **src, int *w, int *h, uint32_t *serial) { (void)cells; (void)src; (void)w; (void)h; (void)serial; return false; }
ls_tui_plot_t *ls_tui_plot(tui_rect cells, int w, int h) { (void)cells; (void)w; (void)h; return NULL; }
void ls_tui_image_ring(tui_rect cells, const uint16_t *src, int w, int h, int x0, int y0, int dx, int dy, uint32_t serial) { (void)cells; (void)src; (void)w; (void)h; (void)x0; (void)y0; (void)dx; (void)dy; (void)serial; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch) { if (cols) *cols = 0; if (rows) *rows = 0; if (cw) *cw = 0; if (ch) *ch = 0; }
#endif

#ifdef LS_WF_NO_TOUCH
#include "ls_tui_touch.h"
void ls_tui_touch_claim(void) {}
unsigned ls_tui_touch_pair(int xy[4]) { (void)xy; return 0; }
uint32_t ls_tui_touch_drags(int *a,int *b,int *c,int *d)
{ *a=*b=*c=*d=0; return 0; }
bool ls_tui_touch_px(int *x,int *y,int *a,int *b,int64_t *us)
{ (void)x; (void)y; (void)a; (void)b; (void)us; return false; }
#endif

#ifdef LS_TUI_CORNER_STUB
int ls_tui_corner_pad(int row) { (void)row; return 0; }
/* No camera hole without ls_tui.c, so pickers have nothing to skirt. */
#include "ls_tui.h"
bool ls_tui_cutout(tui_rect *cells) { if (cells) *cells = tui_rect_make(0, 0, 0, 0); return false; }
#endif
#ifdef LS_TUI_WIDE_STUB
bool ls_tui_is_wide(void) { return true; }
bool ls_keypad_present(void);
bool ls_tui_keyboard_mode(void) { return ls_keypad_present(); }
#endif

/* ---- ADS-B receiver --------------------------------------------------- */

/* adsb_source_t is an enum whose ADSB_SRC_NONE is 0; the header is not on
   every stub user's include path. */
adsb_source_t adsb_active_source(void) { return getenv("LSSIM_ADSB") ? ADSB_SRC_IQ : ADSB_SRC_NONE; }
void adsb_uat_use_picker(void) { }
void adsb_uat_stats(uat_stats_t *out) { if (out) memset(out, 0, sizeof(*out)); }

/* The gain setting, kept here as the back end keeps it: tenths of a dB, 0
   automatic. */
static int s_adsb_gain = 496;
int  lakeshark_adsb_gain_tenths(void) { return s_adsb_gain; }
void lakeshark_adsb_set_gain(int tenths) { s_adsb_gain = tenths < 0 ? 0 : tenths > 496 ? 496 : tenths; }
/* The mini map's FOLLOW mode, kept as app_adsb.c keeps it: -1 until one is
   chosen, which the screen reads as its default. */
static int s_adsb_follow = -1;
int  adsb_map_follow(void) { return s_adsb_follow; }
void adsb_set_map_follow(int mode) { if (mode >= 0 && mode <= 15) s_adsb_follow = mode; }
/* adsb_source.c's mapping, which that file's test checks against the part. */
int adsb_lr_gain_step(int gain_tenths_db)
{
    if (gain_tenths_db <= 0 || gain_tenths_db >= 496) return 13;
    const int step = (gain_tenths_db * 13 + 495) / 496;
    return step < 1 ? 1 : step > 13 ? 13 : step;
}

/* A Mode S session on the LR2021, off until a test starts one. */
#include "ls_lora.h"
bool ls_test_modes_session;
ls_lora_modes_tuning_t ls_test_modes_tuning = { 13, 7, 3076923, false, 0 };
int ls_test_modes_raw = 70;
bool ls_lora_modes_active(void) { return ls_test_modes_session; }
esp_err_t ls_lora_modes_tuning(ls_lora_modes_tuning_t *out)
{
    if (!ls_test_modes_session) return ESP_ERR_INVALID_STATE;
    *out = ls_test_modes_tuning;
    return ESP_OK;
}
esp_err_t ls_lora_modes_set_boost(int boost)
{
    if (!ls_test_modes_session) return ESP_ERR_INVALID_STATE;
    ls_test_modes_tuning.boost = boost;
    return ESP_OK;
}
esp_err_t ls_lora_modes_set_bw(uint32_t hz, uint32_t *chosen_hz)
{
    if (!ls_test_modes_session) return ESP_ERR_INVALID_STATE;
    ls_test_modes_tuning.rx_bw_hz = hz;
    if (chosen_hz) *chosen_hz = hz;
    return ESP_OK;
}
esp_err_t ls_lora_modes_set_threshold(int level_db, bool automatic)
{
    if (!ls_test_modes_session) return ESP_ERR_INVALID_STATE;
    ls_test_modes_tuning.thresh_override = !automatic;
    ls_test_modes_tuning.thresh_level = automatic ? 0 : level_db;
    return ESP_OK;
}
esp_err_t ls_lora_modes_read_threshold(int *raw)
{
    if (!ls_test_modes_session) return ESP_ERR_INVALID_STATE;
    *raw = ls_test_modes_raw;
    return ESP_OK;
}

/* ---- fuel gauge ---------------------------------------------------- */

static ls_gauge_t s_test_gauge;
void ls_shim_gauge(const ls_gauge_t *g)
{ s_test_gauge = g ? *g : (ls_gauge_t){0}; }
bool ls_gauge_present(void) { return s_test_gauge.present; }
bool ls_gauge_get(ls_gauge_t *out)
{
    if (out) *out = s_test_gauge;
    return s_test_gauge.present;
}

/* ---- what feeds the waterfall --------------------------------------- */

/* Stubbed for the tests, real for the simulator. */

#ifndef LS_WF_SOURCE_REAL

static ls_wf_src_t s_src;
int ls_test_wf_pumps, ls_test_wf_releases;

void        ls_wf_source_select(ls_wf_src_t src) { s_src = src; }
ls_wf_src_t ls_wf_source_get(void)               { return s_src; }
const char *ls_wf_source_name(void)              { return "none"; }
void ls_wf_source_view(uint32_t hz) { (void)hz; }
void        ls_wf_source_pump(void)              { ls_test_wf_pumps++; }
bool ls_wf_source_yield_lr_sweep(void) { return true; }
void        ls_wf_source_release(void)           { ls_test_wf_releases++; }
/* FM's SWEEP page starts the sweep through this, so the screen tests
   need it. Selecting is all a stub can honestly do: there is no receiver. */
bool        ls_wf_source_start(ls_wf_src_t src)  { s_src = src; return true; }
static ls_wf_view_t s_wf_view; static uint32_t s_wf_lo, s_wf_hi;
__attribute__((weak)) bool ls_wf_source_set_view(ls_wf_src_t src, ls_wf_view_t view, uint32_t lo, uint32_t hi, const char **why)
{ (void)src; if (why) *why = NULL; s_wf_view = view; s_wf_lo = lo; s_wf_hi = hi; return true; }
__attribute__((weak)) void ls_wf_source_get_view(ls_wf_src_t src, ls_wf_view_t *view, uint32_t *lo, uint32_t *hi)
{ (void)src; *view = s_wf_view; *lo = s_wf_lo; *hi = s_wf_hi; }
__attribute__((weak)) void ls_wf_source_remembered(ls_wf_src_t src, ls_wf_view_t view, uint32_t *lo, uint32_t *hi)
{ (void)src; (void)view; *lo = s_wf_lo; *hi = s_wf_hi; }
__attribute__((weak)) int ls_wf_source_live_spans(ls_wf_src_t src, uint32_t *hz, int max) { (void)src; (void)hz; (void)max; return 0; }
__attribute__((weak)) int ls_wf_source_limits(ls_wf_src_t src, uint32_t (*r)[2], int max) { (void)src; (void)r; (void)max; return 0; }
__attribute__((weak)) void ls_wf_source_listen(void) { }
__attribute__((weak)) bool ls_wf_source_detail(uint32_t *n, uint32_t *hz) { (void)n; (void)hz; return false; }

#endif

/* ---- the receiver a screen asks for ---------------------------------- */

/* The router asks for a receiver on every screen change. There is no
   receiver on a desktop and no radio app registry either, so this records
   nothing and does nothing - the question under test is whether the router
   ASKS, and a test that wants to check that asks the router, not this. */
static bool s_parked;     /* asked for no receiver at all */
void ls_tui_radio_want(const char *mode_name) { s_parked = !mode_name; }
void ls_tui_radio_screen(bool radio_app) { (void)radio_app; }
/* The bench has no receiver, so nothing is ever claimed. A screen
   that lights its lamp off this would light it never here, which is the
   right way for a stub to be wrong. */
const char *ls_test_radio_claimed;
const char *ls_tui_radio_claimed(void) { return ls_test_radio_claimed; }

/* ---- apps loaded from the card --------------------------------------- */

int ls_userapp_load_dir(const char *dir) { (void)dir; return 0; }

const char *ls_test_userapp_error;
const char *ls_userapp_last_error(void)
{ return ls_test_userapp_error ? ls_test_userapp_error : getenv("LSSIM_USERAPP_ERROR"); }

/* ---- the card, the build and the last crash -------------------------- */

#include "ls_sdcard.h"
#include "ls_crash.h"
#include "ls_version.h"

bool ls_test_sd_mounted;
esp_err_t ls_test_sd_result = ESP_ERR_NOT_SUPPORTED;
unsigned ls_test_sd_mount_calls, ls_test_sd_check_calls;
esp_err_t ls_sdcard_mount(void)
{
    ls_test_sd_mount_calls++;
    if (ls_test_sd_result == ESP_OK) ls_test_sd_mounted = true;
    return ls_test_sd_result;
}
void ls_sdcard_unmount(void) { ls_test_sd_mounted = false; }
bool ls_sdcard_mounted(void) { return ls_test_sd_mounted; }

bool ls_sdcard_size(uint64_t *total, uint64_t *free_bytes)
{
    if (getenv("LSSIM_CARD")) {                  /* a 64 GB card, a third used */
        if (total) *total = 63861424128ULL;
        if (free_bytes) *free_bytes = 41203793920ULL;
        return true;
    }
    if (total) *total = ls_test_sd_mounted ? 1024 * 1024 : 0;
    if (free_bytes) *free_bytes = ls_test_sd_mounted ? 512 * 1024 : 0;
    return ls_test_sd_mounted && ls_test_sd_result == ESP_OK;
}

esp_err_t ls_sdcard_check(uint64_t *total, uint64_t *free_bytes)
{
    ls_test_sd_check_calls++;
    ls_sdcard_size(total, free_bytes);
    return ls_test_sd_result;
}

const char *ls_sdcard_name(void) { return ls_test_sd_mounted ? "bench" : NULL; }
void        ls_sdcard_diagnostics(void) { }

bool ls_crash_present(void) { return false; }

/* ls_version_format and ls_version_is_dirty are pure and linked for real
   where a test wants them; only the part that reads the running image is
   stood down. */
void ls_version_get(ls_version_info_t *v)
{
    if (!v) return;
    v->version = "host";
    v->board = "bench";
    v->idf = "none";
    v->date = __DATE__;
    v->time = __TIME__;
}

/* ---- how this boot started ------------------------------------------- */

/* The health page reports the reset cause, which the device reads
   once at startup and keeps. ls_safe_mode.c itself is linked for real - it
   is pure - so only the part that consulted the chip is stood down here.

   A clean power-on, because that is what a host process did. The interesting
   branch is a panic, and a stub claiming one would put the page permanently
   in its alarming state and hide the ordinary one. */
#include "ls_safe_mode.h"

const ls_safe_boot_t *ls_safe_boot_result(void)
{
    static ls_safe_boot_t boot;
    boot.reset = LS_SAFE_RESET_POWERON;
    boot.reset_class = LS_SAFE_CLASS_CLEAN;
    boot.safe = false;
    return &boot;
}

__attribute__((weak)) bool ls_field_owned(void) { return false; }

/* No keyboard board in the simulator: editors show their touch keyboard. */
/* LSSIM_KEYPAD=1 renders a screen as it looks with the keyboard attached. */
/* LSSIM_KEYPAD=1 in the simulator; a test forces it with ls_shim_keypad. */
static int s_keypad_forced = -1;
void ls_shim_keypad(int present) { s_keypad_forced = present; }
bool ls_keypad_present(void)
{
    if (s_keypad_forced >= 0) return s_keypad_forced != 0;
    const char *e = getenv("LSSIM_KEYPAD");
    return e && e[0] == '1';
}

/* No speech engine on the host screens: Settings shows the voice as off,
   unless LSSIM_SPEECH=1 asks to see the rows that need one. */
#include "../../components/lakeshark/audio/speech.h"
bool speech_available(void)
{
    const char *e = getenv("LSSIM_SPEECH");
    return e && e[0] == '1';
}
static speech_voice_t s_voice;
static int s_speech_pct = 100;
speech_voice_t speech_voice_get(void) { return s_voice; }
speech_voice_t speech_voice_step(int dir)
{ s_voice = (speech_voice_t)((s_voice + SPEECH_VOICE_COUNT + dir) % SPEECH_VOICE_COUNT); return s_voice; }
/* LSSIM_VOICES=heart,heart-nano: voices on the card; the first call of
   speech_voice_used() takes LSSIM_VOICE as the one in use. */
static char s_used[SPEECH_VOICE_NAME_MAX];
int speech_card_voices(char (*out)[SPEECH_VOICE_NAME_MAX], int max)
{
    const char *e = getenv("LSSIM_VOICES");
    int n = 0;
    while (e && *e && n < max) {
        const size_t len = strcspn(e, ",");
        snprintf(out[n++], SPEECH_VOICE_NAME_MAX, "%.*s", (int)len, e);
        e += len + (e[len] == ',');
    }
    return n;
}
bool speech_voice_use(const char *name)
{
    s_used[0] = 0;
    for (int i = 0; i < SPEECH_VOICE_COUNT; i++)
        if (!strcmp(name, speech_voice_name((speech_voice_t)i))) { s_voice = (speech_voice_t)i; return true; }
    snprintf(s_used, sizeof(s_used), "%s", name);
    return true;
}
void speech_voice_used(char *out, size_t n)
{
    static bool asked;
    const char *e = asked ? NULL : getenv("LSSIM_VOICE");
    if (!asked) speech_voice_use(e && *e ? e : "cockpit");
    asked = true;
    snprintf(out, n, "%s", s_used[0] ? s_used : speech_voice_name(s_voice));
}
speech_result_t speech_say_async(const char *t) { (void)t; return SPEECH_UNAVAILABLE; }
void speech_cancel(void) {}
static bool sim_alerts[SPEAK_KIND_COUNT];
bool speech_alert_enabled(speak_kind_t kind) { return (unsigned)kind < SPEAK_KIND_COUNT && sim_alerts[kind]; }
void speech_alert_set(speak_kind_t kind, bool on) { if ((unsigned)kind < SPEAK_KIND_COUNT) sim_alerts[kind] = on; }
static bool s_speech_clear;
bool speech_clear_get(void) { return s_speech_clear; }
void speech_clear_set(bool on) { s_speech_clear = on; }
void settings_speech_clear_set(bool on) { (void)on; }
int  speech_volume_get(void) { return s_speech_pct; }
void speech_volume_set(int pct) { s_speech_pct = pct; }
void settings_speech_volume_set(int pct) { (void)pct; }
void audio_out_ensure_unmuted(void) {}

#include "../../components/lakeshark/audio/audio_events.h"
static audio_mode_t s_callout[AUDIO_EVT_KIND_COUNT];
static audio_mesh_say_t s_mesh_say;
audio_mode_t audio_event_mode_get(audio_evt_kind_t k) { return s_callout[k]; }
audio_mode_t audio_event_mode_cycle(audio_evt_kind_t k)
{ s_callout[k] = (audio_mode_t)((s_callout[k] + 1) % AUD_MODE_COUNT); return s_callout[k]; }
void audio_events_play_test(void) {}
audio_mesh_say_t audio_events_mesh_say_get(void) { return s_mesh_say; }
audio_mesh_say_t audio_events_mesh_say_cycle(void)
{ s_mesh_say = (audio_mesh_say_t)((s_mesh_say + 1) % AUD_MESH_COUNT); return s_mesh_say; }
void audio_event_mode_set(audio_evt_kind_t k, audio_mode_t m) { s_callout[k] = m; }
void audio_events_mesh_say_set(audio_mesh_say_t m) { s_mesh_say = m; }
static bool s_mesh_direct;
bool audio_events_mesh_direct_only(void) { return s_mesh_direct; }
void audio_events_mesh_set_direct_only(bool on) { s_mesh_direct = on; }
const char *audio_mesh_say_label(audio_mesh_say_t m) { (void)m; return "sender"; }
void audio_events_mesh_message(const char *text, bool direct) { (void)text; (void)direct; }

static bool s_key_dim = true;
bool display_ctl_keyboard_dim(void) { return s_key_dim; }
void display_ctl_set_keyboard_dim(bool on) { s_key_dim = on; }

#ifndef LS_WF_SETTINGS_FAKE
uint32_t settings_get_waterfall(uint32_t fallback) { return fallback; }
void settings_set_waterfall(uint32_t value) { (void)value; }
#endif

/* LSSIM_ADSB_STATUS: the receiver's word, e.g. "radio busy: retrying". */
const char *adsb_receiver_status(void)
{
    const char *s = getenv("LSSIM_ADSB_STATUS");
    return s && s[0] ? s : "no receiver: attach radio";
}
const char *adsb_active_source_name(void) { return "none"; }
void adsb_chip_diag_reset(void) { }
void adsb_chip_diag_snapshot(adsb_chip_diag_t *out) { if (out) memset(out, 0, sizeof(*out)); }
#include "ls_mesh.h"
void ls_mesh_socket_get(ls_mesh_socket_t *out)
{ if (out) { memset(out, 0, sizeof(*out)); strcpy(out->chip, "none");
    strcpy(out->owner, "none"); strcpy(out->mode, "LoRa");
    /* LSSIM_LORA_HOLDER: the task that has the LoRa radio until its app is stopped. */
    const char *who = getenv("LSSIM_LORA_HOLDER");
    if (who && !s_parked) { out->held = out->present = true; strncpy(out->owner, who, sizeof(out->owner) - 1); } } }
/* MESH's primary-mesh row and its radio-front lease: the bench has
   MeshCore only and no radio to lend. */
__attribute__((weak)) int ls_mesh_primary(void) { return 0; }
__attribute__((weak)) esp_err_t ls_mesh_set_primary(int p) { return p ? ESP_ERR_NOT_SUPPORTED : ESP_OK; }
__attribute__((weak)) void ls_mesh_radio_front(bool on) { (void)on; }

#ifdef LS_WF_SOURCE_REAL
/* Simulator has no raw hardware FIFO. LSSIM_LRIQ=hump stands in for the
   LR2021's channel with nothing on the air: complex white noise through a
   low-pass over the middle 60% of the span, over a floor ~36 dB down - the
   receive filter's own shape, which BAND drew solid red. LSSIM_LRIQ=carrier
   adds a tone a quarter of the way up, ~20 dB over the noise, from 3 s. Each call is
   one 512-pair block, the session's slot, at the sim clock. */
#include "lr_iq_spectrum.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
static uint32_t s_sim_iq_hz;
static uint64_t s_sim_iq_pair;
static uint32_t s_sim_rng = 0x2468ace1u;
static float sim_gauss(void)
{
    float u, v;
    do { s_sim_rng ^= s_sim_rng << 13; s_sim_rng ^= s_sim_rng >> 17; s_sim_rng ^= s_sim_rng << 5;
         u = ((s_sim_rng >> 8) + 0.5f) / 16777216.0f;
         s_sim_rng ^= s_sim_rng << 13; s_sim_rng ^= s_sim_rng >> 17; s_sim_rng ^= s_sim_rng << 5;
         v = ((s_sim_rng >> 8) + 0.5f) / 16777216.0f; } while (u <= 0.0f);
    return sqrtf(-2.0f * logf(u)) * cosf(6.2831853f * v);
}
static void sim_iq_block(uint32_t now_ms)
{
    enum { N = 512, TAPS = 63 };
    static float taps[TAPS], hre[TAPS], him[TAPS];
    static bool ready;
    if (!ready) {
        for (int k = 0; k < TAPS; k++) {
            const float m = (float)(k - TAPS / 2), fc = 0.30f;
            const float sinc = m == 0.0f ? 2.0f * fc : sinf(6.2831853f * fc * m) / (3.14159265f * m);
            taps[k] = sinc * (0.54f - 0.46f * cosf(6.2831853f * (float)k / (TAPS - 1)));
        }
        ready = true;
    }
    /* The tone keys up three seconds in: one there from the start is the
       floor by definition, as on the air. */
    static uint32_t t0;
    if (!t0) t0 = now_ms ? now_ms : 1;
    const bool tone = !strcmp(getenv("LSSIM_LRIQ"), "carrier") && now_ms - t0 >= 3000;
    static uint8_t buf[N * 4];
    for (int n = 0; n < N; n++) {
        memmove(hre, hre + 1, sizeof(float) * (TAPS - 1));
        memmove(him, him + 1, sizeof(float) * (TAPS - 1));
        hre[TAPS - 1] = sim_gauss(); him[TAPS - 1] = sim_gauss();
        float re = 0, im = 0;
        for (int k = 0; k < TAPS; k++) { re += taps[k] * hre[k]; im += taps[k] * him[k]; }
        const float a = 6000.0f;
        re = re * a + sim_gauss() * a * 0.016f;
        im = im * a + sim_gauss() * a * 0.016f;
        if (tone) {
            const double ph = 6.283185307 * -0.25 * (double)(s_sim_iq_pair + (uint64_t)n);
            re += (float)(a * 1.6 * cos(ph)); im += (float)(a * 1.6 * sin(ph));
        }
        const int16_t i16 = (int16_t)(re > 32767 ? 32767 : re < -32767 ? -32767 : re);
        const int16_t q16 = (int16_t)(im > 32767 ? 32767 : im < -32767 ? -32767 : im);
        buf[4*n] = (uint8_t)i16; buf[4*n+1] = (uint8_t)((uint16_t)i16 >> 8);
        buf[4*n+2] = (uint8_t)q16; buf[4*n+3] = (uint8_t)((uint16_t)q16 >> 8);
    }
    lr_spec_feed(buf, sizeof(buf), s_sim_iq_pair, 1, now_ms, true);
    s_sim_iq_pair += N;
}
esp_err_t lr_wf_start(uint32_t hz)
{
    if (!getenv("LSSIM_LRIQ")) { (void)hz; return ESP_ERR_NOT_SUPPORTED; }
    if (hz != s_sim_iq_hz) { s_sim_iq_hz = hz; lr_spec_begin(hz); }
    /* Enough blocks to finish a row whenever the clock has moved a row on. */
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    for (int k = 0; k < 3; k++) sim_iq_block(now);
    return ESP_OK;
}
void lr_wf_stop(void) { if (s_sim_iq_hz) { s_sim_iq_hz = 0; lr_spec_end(); } }
/* The waterfall and RF SURVEY start tagged, consumer-less sessions. */
#include "lr_wf_session.h"
esp_err_t lr_wf_start_broadcast(uint32_t hz, lr_wf_consumer_t consume)
{ (void)hz; (void)consume; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr_wf_start_consumer(uint32_t hz, lr_wf_consumer_t consume, void *ctx)
{
    (void)ctx;
    return consume ? ESP_ERR_NOT_SUPPORTED : lr_wf_start(hz);
}
bool lr_wf_stop_if(lr_wf_consumer_t consume, void *ctx)
{
    (void)ctx;
    if (consume || !s_sim_iq_hz) return false;
    lr_wf_stop();
    return true;
}
/* No live I/Q capture holds a simulated LR2021. */
bool lr20xx_stream_source2_active(void) { return false; }
__attribute__((weak)) void lr20xx_scan_wide(int cols) { (void)cols; }
__attribute__((weak)) bool lr20xx_scan_fft_ok(void) { return false; }
__attribute__((weak)) int lr20xx_scan_wide_cols(void) { return 0; }
__attribute__((weak)) int lr20xx_scan_wide_points(void) { return 0; }
__attribute__((weak)) int lr20xx_scan_wide_at(void) { return 0; }
__attribute__((weak)) bool lr20xx_scan_is_wide(void) { return false; }
__attribute__((weak)) uint32_t lr20xx_scan_wide_passes(void) { return 0; }
__attribute__((weak)) uint32_t lr20xx_scan_wide_gap_ms(void) { return 0; }
esp_err_t lr_wf_set_wide(bool on, int32_t offset_hz) { (void)on; (void)offset_hz; return ESP_OK; }
void lr_wf_set_wide_chip(bool on) { (void)on; }
#include "lr_wf_session.h"
void lr_wf_wide_get(lr_wf_wide_status *out) { memset(out, 0, sizeof(*out)); }
#endif

__attribute__((weak)) void ls_tui_last_cost(uint32_t *us, int *cells)
{ if (us) *us = 0; if (cells) *cells = 0; }

/* The screens ask which LoRa chip is fitted; the simulator has the SX1262. */
#include "ls_lora.h"
__attribute__((weak)) ls_lora_chip_t ls_lora_chip(void) { return LS_LORA_CHIP_SX126X; }
__attribute__((weak)) uint32_t ls_lora_caps(void) { return LS_LORA_CAP_LORA | LS_LORA_CAP_FSK; }
static uint32_t s_fm_bcast_stub;
/* LSSIM_V4=1: the dongle with a shortwave path of its own. */
bool rtl_adapter_blog_v4(void) { return getenv("LSSIM_V4") != NULL; }
static uint64_t s_fm_memory[12][2];
uint64_t settings_get_fm_memory(int slot, int word) { return s_fm_memory[slot][word]; }
void settings_set_fm_memory(int slot, int word, uint64_t packed) { s_fm_memory[slot][word] = packed; }
uint32_t settings_get_fm_bcast(uint32_t fallback) { return s_fm_bcast_stub ? s_fm_bcast_stub : fallback; }
void settings_set_fm_bcast(uint32_t value) { s_fm_bcast_stub = value; }
static uint8_t s_dmr_bp_key_stub;
uint8_t settings_get_dmr_bp_key(void) { return s_dmr_bp_key_stub; }
bool settings_set_dmr_bp_key(uint8_t key) { s_dmr_bp_key_stub = key; return true; }
static bool s_dmr_voice_stub, s_dmr_hear_stub;
bool settings_get_dmr_voice(void) { return s_dmr_voice_stub; }
bool settings_set_dmr_voice(bool on) { s_dmr_voice_stub = on; return true; }
bool settings_get_dmr_hear_encrypted(void) { return s_dmr_hear_stub; }
bool settings_set_dmr_hear_encrypted(bool on) { s_dmr_hear_stub = on; return true; }

#ifdef LS_TUI_IMAGE_STUB
void ls_tui_image_pan(tui_rect r,const uint16_t *p,int w,int h,uint32_t serial,uint32_t epoch,int32_t x,int32_t y,uint16_t ground) {
    (void)epoch;(void)x;(void)y;(void)ground;ls_tui_image(r,p,w,h,serial);
}

#endif
