/* The built-in action set. */

#include "ls_action.h"
#include "ls_lap_system.h"
#include "../../../app-sdk/include/lap_dissect.h"
#include "scan_engine.h"
#include "ls_tui_screen.h"
#include "ls_waterfall.h"
#include "ls_map.h"
#include "ls_numpad.h"
#include "ls_keyboard.h"
#include "ls_picker.h"
#include "ls_app.h"
#include "ls_store.h"
#include "ls_gps.h"
#include "ls_track_log.h"
/* The saved home, the fallback under a live fix. */
#include "core/settings.h"
#include "core/location_pref.h"

#include <string.h>
#include <stdio.h>
#include <math.h>
#include "esp_timer.h"

#include "apps/fm/fm_state.h"
#include "apps/fm/fm_bcast.h"
#include "apps/fm/fm_memory.h"
#include "apps/fm/fm_hf.h"
#include "ls_lora.h"
#include "radio/ls_radio_hf.h"
#include "lakeshark_backend.h"
#include "p25_state.h"
#include "audio/audio_out.h"
#include "ls_mesh.h"
#include "ls_textpack.h"

bool lakeshark_fm_set_freq(uint32_t hz);
void lakeshark_p25_set_freq(uint32_t hz);
void lakeshark_fm_set_mode(int mode);
int  lakeshark_fm_get_mode(void);

#include "ls_cells.h"
#include "ls_mhz.h"
static ls_act_status_t a_maps_get(const ls_args_t *in,ls_val_t *out) { (void)out;return ls_cells_state_action(false,in->v[0].s)?LS_ACT_OK:LS_ACT_BUSY; }
static ls_act_status_t a_maps_remove(const ls_args_t *in,ls_val_t *out) { (void)out;return ls_cells_state_action(true,in->v[0].s)?LS_ACT_OK:LS_ACT_BUSY; }
static ls_act_status_t a_maps_refresh(const ls_args_t *in,ls_val_t *out) { (void)in;(void)out;return ls_cells_action(4,0)?LS_ACT_OK:LS_ACT_BUSY; }
/* ---- gps --------------------------------------------------------------- */

/* Start or stop recording the track. */

static ls_act_status_t a_track_rec(const ls_args_t *in, ls_val_t *out)
{
    const bool want = (in->v[0].i != 0);
    if (want) {
        const esp_err_t e = ls_track_rec_start();
        if (e != ESP_OK) return LS_ACT_UNAVAILABLE;
    } else {
        ls_track_rec_stop();
    }
    out->kind = LS_VAL_BOOL;
    out->i = ls_track_rec_running();
    return LS_ACT_OK;
}

static ls_act_status_t a_gps_on(const ls_args_t *in, ls_val_t *out)
{
    const bool want = (in->v[0].i != 0);
    if (want) {
        if (ls_gps_start() != ESP_OK) return LS_ACT_UNAVAILABLE;
    } else {
        ls_gps_stop();
    }
    /* Report what was actually achieved - powered or not - rather
       than whether it has started talking yet, which it will not have done
       for a second or two after a start. */
    out->kind = LS_VAL_BOOL;
    out->i = ls_gps_running();
    return LS_ACT_OK;
}

/* ---- map --------------------------------------------------------------- */

static ls_act_status_t a_map_zoom(const ls_args_t *in, ls_val_t *out)
{
    const int dz = (int)in->v[0].i;
    if (dz < -8 || dz > 8) return LS_ACT_BADARG;
    ls_map_zoom_by(dz);
    out->kind = LS_VAL_INT;
    out->i = ls_map_zoom();
    return LS_ACT_OK;
}

const char *ls_scr_map_reload(void);

static ls_act_status_t a_map_reload(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    const char *why = ls_scr_map_reload();
    out->kind = LS_VAL_TEXT;
    out->s = why ? why : "archive loaded";
    return why ? LS_ACT_UNAVAILABLE : LS_ACT_OK;
}

/* Open the map, and centre it if there is anything to centre on. */

static ls_act_status_t a_map_here(const ls_args_t *in, ls_val_t *out)
{
    (void)in;

    /* Three answers, in order, and the last one always exists. */

    const char *how = NULL;

    ls_gps_state_t g;
    ls_gps_get(&g);
    const int64_t now = esp_timer_get_time();
    if (g.fix && g.last_fix_us > 0 && now >= g.last_fix_us &&
        now - g.last_fix_us <= 10000000 && isfinite(g.lat_deg) && isfinite(g.lon_deg) &&
        fabs(g.lat_deg) <= 85 && fabs(g.lon_deg) <= 180) {
        ls_map_center(g.lat_deg, g.lon_deg);
        ls_map_follow_set(true);
        how = "centred on the fix";
    }
    if (!how) {
        float hlat, hlon;
        if (settings_get_home(&hlat, &hlon)) {
            ls_map_center((double)hlat, (double)hlon);
            how = "no fix - centred on the saved home";
        }
    }
    if (!how && ls_map_go_last_good())
        how = "no fix - back to the last view that had tiles under it";
    if (!how) how = "no fix and nowhere known to go - the map has not drawn yet";

    const ls_app_t *app = ls_app_by_id("map");
    const int idx = (app && app->screen) ? ls_tui_screen_index_of(app->screen)
                                         : -1;
    if (idx >= 0) ls_tui_screen_show(idx);

    out->kind = LS_VAL_TEXT;
    out->s = idx < 0 ? "this build has no map screen" : how;
    return LS_ACT_OK;
}

/* Saving home is explicit. Never turn an unavailable/stale fix into a location. */
static void home_feedback(const char *title,const char *message)
{
    ls_picker_open(title,NULL);
    ls_picker_add("OK",message);
    ls_tui_status_set(message,NULL);
}
static void home_save(double lat, double lon)
{
    if (!isfinite(lat) || !isfinite(lon) || fabs(lat)>85 || fabs(lon)>180) {
        home_feedback("HOME UNCHANGED", LS_TEXT(t_ls_action_builtin_use_latitude_85_85, "Use latitude -85..85, longitude -180..180"));
        return;
    }
    if (!settings_set_home((float)lat, (float)lon)) {
        home_feedback("SAVE FAILED", LS_TEXT(t_ls_action_builtin_home_unchanged_try_again, "Home unchanged; try again"));
        return;
    }
    ls_map_follow_set(false);
    ls_map_center(lat, lon);
    char message[48];
    LS_SNPRINTF(t_ls_action_builtin_5f_5f_remembered, message,sizeof(message),"%.5f, %.5f (remembered)",lat,lon);
    home_feedback("HOME SAVED",message);
}
static void home_coordinates(const char *text)
{
    double lat,lon;
    if (!location_parse_pair(text,&lat,&lon)) {
        home_feedback("HOME UNCHANGED",LS_TEXT(t_ls_action_builtin_enter_decimal_latitude_longitude, "Enter decimal latitude, longitude"));return;
    }
    home_save(lat,lon);
}
static void home_choice(int choice)
{
    double lat=0,lon=0;
    if(choice==2) { ls_val_t out; a_map_here(NULL,&out); return; }
    if(choice==1) {
        float a=0,b=0; char initial[48]="";
        if(settings_get_home(&a,&b)) snprintf(initial,sizeof(initial),"%.5f, %.5f",(double)a,(double)b);
        ls_keyboard_open("HOME: LAT, LON",initial,47,home_coordinates);
        return;
    }
    if(choice==0) {
        ls_gps_state_t g; ls_gps_get(&g);
        int64_t now=esp_timer_get_time();
        if(!g.fix || !g.last_fix_us || now<g.last_fix_us || now-g.last_fix_us>10000000) {
            home_feedback("NO GPS FIX","Use map instead"); return;
        }
        lat=g.lat_deg; lon=g.lon_deg;
    } else if(choice==3) {
        /* World tiles (MAP's Auto default where the card has no local map)
           are a map with a centre too. */
        if(!ls_map_archive() && !ls_map_world() && !ls_map_cartocore_style()) {home_feedback("NO MAP OPEN","Open MAPS first");return;}
        ls_map_get_center(&lat,&lon);
    } else return;
    if(!isfinite(lat)||!isfinite(lon)||fabs(lat)>85||fabs(lon)>180) {
        home_feedback("HOME UNCHANGED","Invalid position"); return;
    }
    home_save(lat,lon);
}
static ls_act_status_t a_map_home(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    (void)ls_gps_start();
    ls_picker_open("SET HOME",home_choice);
    ls_picker_add("Use my GPS position",NULL);
    float lat,lon;
    ls_picker_add(LS_TEXT(t_ls_action_builtin_enter_latitude_longitude, "Enter latitude, longitude"),
                  settings_get_home(&lat,&lon) ? "set" : "none");
    ls_picker_add(LS_TEXT(t_ls_action_builtin_choose_a_place_on, "Choose a place on the map"),NULL);
    ls_picker_add(LS_TEXT(t_ls_action_builtin_save_map_center_as, "Save map center as home"),NULL);
    out->kind=LS_VAL_TEXT;out->s="Choose how to set home";
    return LS_ACT_OK;
}

static ls_act_status_t a_map_follow(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    const bool enable = !ls_map_following();
    if (enable && ls_gps_start() != ESP_OK) {
        out->kind = LS_VAL_TEXT;
        out->s = "GPS receiver unavailable";
        return LS_ACT_UNAVAILABLE;
    }
    ls_map_follow_set(enable);
    out->kind = LS_VAL_TEXT;
    out->s = enable ? "GPS follow on; waiting for a fresh fix" : "GPS follow off";
    return LS_ACT_OK;
}

/* ---- ui ---------------------------------------------------------------- */

static ls_act_status_t a_ui_screen(const ls_args_t *in, ls_val_t *out)
{
    int n = (int)in->v[0].i;
    if (n < 0 || n >= ls_tui_screen_count()) return LS_ACT_BADARG;
    ls_tui_screen_show(n);
    out->kind = LS_VAL_TEXT;
    out->s = ls_tui_screen_name(n);
    return LS_ACT_OK;
}

static ls_act_status_t a_ui_next(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_tui_screen_next();
    out->kind = LS_VAL_TEXT;
    out->s = ls_tui_screen_name(ls_tui_screen_current());
    if (!out->s) out->s = "-";
    return LS_ACT_OK;
}

static ls_act_status_t a_ui_prev(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_tui_screen_prev();
    out->kind = LS_VAL_TEXT;
    out->s = ls_tui_screen_name(ls_tui_screen_current());
    if (!out->s) out->s = "-";
    return LS_ACT_OK;
}

/* STORE at an app's card: what an SD app may do to the interface (READ, as
   any app is granted), so it can send people to another app, as MESHTASTIC
   sends them to MESH LANGUAGES. The switch is made at the next frame. */
static ls_act_status_t a_store_open(const ls_args_t *in, ls_val_t *out)
{
    if (!ls_store_focus(in->v[0].s)) return LS_ACT_UNAVAILABLE;
    out->kind = LS_VAL_TEXT;
    out->s = "STORE";
    return LS_ACT_OK;
}

/* ---- waterfall --------------------------------------------------------- */

static ls_act_status_t wf_apply(ls_wf_cfg_t *c, ls_val_t *out, long shown)
{
    ls_wf_cfg_set(c);
    out->kind = LS_VAL_INT;
    out->i = shown;
    return LS_ACT_OK;
}

static ls_act_status_t a_wf_palette(const ls_args_t *in, ls_val_t *out)
{
    long v = in->v[0].i;
    if (v < 0 || v >= LS_WF_PAL__COUNT) return LS_ACT_BADARG;
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.palette = (uint8_t)v;
    return wf_apply(&c, out, v);
}

static ls_act_status_t a_wf_split(const ls_args_t *in, ls_val_t *out)
{
    long v = in->v[0].i;
    if (v != 0 && v != 25 && v != 50 && v != 75 && v != 100) return LS_ACT_BADARG;
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.split_pct = (uint8_t)v;
    return wf_apply(&c, out, v);
}

static ls_act_status_t a_wf_grain(const ls_args_t *in, ls_val_t *out)
{
    long v = in->v[0].i;
    if (v < 0 || v >= LS_WF_GRAIN__COUNT) return LS_ACT_BADARG;
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.grain = (uint8_t)v;
    return wf_apply(&c, out, v);
}

static ls_act_status_t a_wf_range(const ls_args_t *in, ls_val_t *out)
{
    long v = in->v[0].i;
    if (v < 4 || v > 16) return LS_ACT_BADARG;
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.range = (uint8_t)v;
    return wf_apply(&c, out, v);
}

static ls_act_status_t a_wf_ref(const ls_args_t *in, ls_val_t *out)
{
    long v = in->v[0].i;
    if (v < -8 || v > 8) return LS_ACT_BADARG;
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.ref = (int8_t)v;
    return wf_apply(&c, out, v);
}

static ls_act_status_t a_wf_pause(const ls_args_t *in, ls_val_t *out)
{
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.paused = in->v[0].i != 0;
    return wf_apply(&c, out, c.paused);
}

static ls_act_status_t a_wf_peak(const ls_args_t *in, ls_val_t *out)
{
    ls_wf_cfg_t c = *ls_wf_cfg();
    c.peak_hold = in->v[0].i != 0;
    return wf_apply(&c, out, c.peak_hold);
}

/* ---- tune -------------------------------------------------------------- */

/* The receiver's own modes - NFM, WFM and the AM family - tune from 500 kHz
   (HF: direct sampling, the Blog V4's upconverter or the HackRF), as any
   general receiver does. The decoder modes keep the tuner's 24 MHz floor:
   nothing they decode lives below it. SHORTWAVE and `hf` get to HF from any
   mode (fm_hf_tune). */
static uint32_t fm_floor_hz(void)
{
    return FM.mode == FM_MODE_AM || FM.mode == FM_MODE_LISTEN || FM.mode == FM_MODE_WFM
         ? LS_HF_MIN_HZ : LS_RTL_TUNER_MIN_HZ;
}

static ls_act_status_t a_fm_freq(const ls_args_t *in, ls_val_t *out)
{
    float mhz = in->v[0].kind == LS_VAL_INT ? (float)in->v[0].i : in->v[0].f;

    if (mhz < fm_floor_hz() / 1e6f || mhz > 1766.0f) return LS_ACT_BADARG;
    scan_engine_stop();
    lakeshark_fm_set_freq(ls_mhz_to_hz(mhz));
    out->kind = LS_VAL_FLOAT; out->f = mhz;
    return LS_ACT_OK;
}

static ls_act_status_t a_fm_freq_hz(const ls_args_t *in, ls_val_t *out)
{
    const int32_t hz = in->v[0].i;
    if (hz < (int32_t)fm_floor_hz() || hz > 1766000000) return LS_ACT_BADARG;
    scan_engine_stop();
    /* A refused tune (a lock elsewhere, AIS's fixed centre) is a failure:
       answered OK, FREQS went on to lock the carrier it had not reached. */
    if (!lakeshark_fm_set_freq((uint32_t)hz)) return LS_ACT_FAILED;
    out->kind = LS_VAL_INT;
    out->i = hz;
    return LS_ACT_OK;
}

static ls_act_status_t a_p25_freq(const ls_args_t *in, ls_val_t *out)
{
    float mhz = in->v[0].kind == LS_VAL_INT ? (float)in->v[0].i : in->v[0].f;
    if (mhz < 24.0f || mhz > 1766.0f) return LS_ACT_BADARG;
    scan_engine_stop();
    /* The argument is a float: 851.0125 arrives 12 Hz high, and a float
       product added 32 Hz steps on top. ls_mhz_to_hz() lands on the
       decimal that was typed. */
    lakeshark_p25_set_freq(ls_mhz_to_hz(mhz));
    out->kind = LS_VAL_FLOAT; out->f = mhz;
    return LS_ACT_OK;
}

/* Open the keypad on a frequency, and tune to whatever comes back. */

static void tuned_p25(double mhz)
{
    ls_args_t a = { .n = 1 };
    a.v[0].kind = LS_VAL_FLOAT;
    a.v[0].f = (float)mhz;
    (void)ls_action_call("p25.freq", &a, NULL, LS_CAP_TUNE);
}

static void tuned_fm(double mhz)
{
    scan_engine_stop();
    ls_args_t a = { .n = 1 };
    a.v[0].kind = LS_VAL_FLOAT;
    a.v[0].f = (float)mhz;
    /* A typed carrier is an explicit user choice.  Keep it authoritative
       across MODE and SWEEP until the user selects a band or unlocks it.

       Release before tuning and take it again after. Locking first meant the
       lock captured the frequency being left, and every other tuning path now
       refuses a move away from the locked carrier, so the typed frequency was
       refused for differing from the one just captured. Typing an exact
       carrier is the most deliberate act on the screen; it wins, and then it
       is what is held. */
    lakeshark_fm_frequency_lock(false);
    if (ls_action_call("fm.freq", &a, NULL, LS_CAP_TUNE) == LS_ACT_OK)
        lakeshark_fm_frequency_lock(true);
}

static ls_act_status_t a_p25_tune(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_numpad_open("P25 FREQUENCY", "MHz",
                   (double)lakeshark_p25_get_freq() / 1e6, tuned_p25);
    out->kind = LS_VAL_TEXT;
    out->s = "type it";
    return LS_ACT_OK;
}

static ls_act_status_t a_fm_tune(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    ls_numpad_open("FM FREQUENCY", "MHz",
                   (double)lakeshark_fm_get_freq() / 1e6, tuned_fm);
    out->kind = LS_VAL_TEXT;
    out->s = "type it";
    return LS_ACT_OK;
}

/* The action broker checks the receive grant before entry. All writes
   here are temporary. Only the operator saves to shared receiver memory. */
static ls_act_status_t a_fm_broadcast(const ls_args_t *in, ls_val_t *out)
{
    const char *s = in->v[0].s;
    static char answer[96];
    if (!s) return LS_ACT_BADARG;
    fm_wfm_status_t st;
    fm_wfm_status(&st);
    fm_band_t scan;
    fm_band_snapshot(&scan);
    answer[0] = 0;
    if (!strcmp(s, "status"))
        snprintf(answer, sizeof(answer), "%s %d %u %d", scan.running ? "search" :
                 scan.failed ? "timeout" : st.running ? "live" : "idle",
                 scan.checked, (unsigned)scan.elapsed_ms, fm_wfm_us());
    else if (!strncmp(s, "hit", 3) || !strncmp(s, "mem", 3)) {
        int i = 0;
        if (!s[3]) return LS_ACT_BADARG;
        for (const char *p = s + 3; *p; ++p) {
            if (*p < '0' || *p > '9' || i > 100) return LS_ACT_BADARG;
            i = i * 10 + *p - '0';
        }
        if (*s == 'm') {
            const fm_memory_t *m = fm_memory_at(i);
            if (!m) return LS_ACT_BADARG;
            if (m->hz && m->rx == FM_RX_WFM)
                snprintf(answer, sizeof(answer), "%u %s", (unsigned)m->hz, m->name);
        } else {
            if (i >= FM_BAND_COUNT) return LS_ACT_BADARG;
            for (int k = 0; k < scan.checked; ++k)
                if (scan.quality[k] && i-- == 0) {
                    snprintf(answer, sizeof(answer), "%u %u", FM_BAND_HZ(k), scan.quality[k]);
                    break;
                }
        }
    } else if (!strcmp(s, "stop")) fm_band_request(false);
    else if (!strcmp(s, "source"))
        snprintf(answer, sizeof(answer), "%s", !st.running ||
            st.hz != FM.freq_hz ? "idle" : FM.lr_iq_active ? "lr" : "usb");
    else if (!strcmp(s, "lr") || !strcmp(s, "radio")) {
        bool lr = *s == 'l';
        if (FM.mode != FM_MODE_WFM || (lr && (ls_lora_chip() != LS_LORA_CHIP_LR20XX ||
            FM.freq_hz < FM_BAND_HZ(0) || FM.freq_hz > FM_BAND_HZ(FM_BAND_COUNT-1))))
            return LS_ACT_UNAVAILABLE;
        if (scan.running || scan_engine_active()) return LS_ACT_BUSY;
        fm_wfm_prefer_lr(lr);
    } else if (!st.running || FM.mode != FM_MODE_WFM) return LS_ACT_UNAVAILABLE;
    else if (!strcmp(s, "search")) {
        if (lakeshark_fm_frequency_locked() || scan_engine_active() || scan.running) return LS_ACT_BUSY;
        fm_band_request(true);
    } else if (!strcmp(s, "50") || !strcmp(s, "75") || !strcmp(s, "default"))
        fm_wfm_set_us(*s == '5' ? 50 : *s == '7' ? 75 : 0);
    else if (scan.running || st.hz != FM.freq_hz) return LS_ACT_BUSY;
    else if (!strcmp(s, "pilot"))
        snprintf(answer, sizeof(answer), "%d %d", st.pilot, st.stereo);
    else if (!strcmp(s, "errors"))
        snprintf(answer, sizeof(answer), "%u %u %u", (unsigned)st.rds.blocks_ok,
                 (unsigned)st.rds.blocks_fixed, (unsigned)st.rds.blocks_bad);
    else if (!st.rds.synced) return LS_ACT_UNAVAILABLE;
    else if (!strcmp(s, "ps")) snprintf(answer, sizeof(answer), "%s", st.rds.ps);
    else if (!strcmp(s, "text")) snprintf(answer, sizeof(answer), "%s", st.rds.rt);
    else if (!strcmp(s, "pty"))
        snprintf(answer, sizeof(answer), "%u %s", st.rds.pty,
                 rds_pty_name(st.rds.pty, !fm_bcast_opt(FM_BC_PTY_EU)));
    else return LS_ACT_BADARG;
    out->kind = LS_VAL_TEXT;
    out->s = answer;
    return LS_ACT_OK;
}

static ls_act_status_t a_fm_submode(const ls_args_t *in, ls_val_t *out)
{
    static const struct { const char *name; int mode; } modes[] = {
        { "listen", FM_MODE_LISTEN }, { "scan", FM_MODE_SCAN },
        { "pocsag", FM_MODE_POCSAG }, { "acars", FM_MODE_ACARS },
        { "flex",   FM_MODE_FLEX   }, { "wfm",  FM_MODE_WFM   },
        { "am",     FM_MODE_AM     },
        { "same",   FM_MODE_SAME   }, { "aprs", FM_MODE_APRS }, { "ais", FM_MODE_AIS },
    };
    const char *want = in->v[0].s;
    if (!want) return LS_ACT_BADARG;
    for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        if (strcasecmp(want, modes[i].name)) continue;
        if (modes[i].mode == FM_MODE_LISTEN) scan_engine_set_mixed(false);
        else                                 scan_engine_stop();
        lakeshark_fm_set_mode(modes[i].mode);
        out->kind = LS_VAL_TEXT; out->s = modes[i].name;
        return LS_ACT_OK;
    }
    return LS_ACT_BADARG;
}

/* The receiver's mode by name, on the frequency it is on: nfm wfm am sam usb
   lsb ssb cw cw-l cw-u dsb (fm_hf.h's one list). */
static ls_act_status_t a_fm_rx(const ls_args_t *in, ls_val_t *out)
{
    int rx = -1, lower = -1;
    if (!in->v[0].s || !fm_rx_parse(in->v[0].s, FM.freq_hz, &rx, &lower)) return LS_ACT_BADARG;
    if (lower >= 0) fm_hf_set_cw_lower(lower != 0);
    scan_engine_stop();
    lakeshark_fm_set_rx(rx);
    out->kind = LS_VAL_TEXT;
    out->s = fm_rx_label_now(rx);
    return LS_ACT_OK;
}

extern const char *ls_gain_command(const char *) __attribute__((weak));
static ls_act_status_t a_rx_gain(const ls_args_t *in, ls_val_t *out)
{
    if (!ls_gain_command || !in->v[0].s) return LS_ACT_BADARG;
    out->kind = LS_VAL_TEXT;
    out->s = ls_gain_command(in->v[0].s);
    return out->s ? LS_ACT_OK : LS_ACT_BADARG;
}

static ls_act_status_t a_fm_gain(const ls_args_t *in, ls_val_t *out)
{
    const float db = in->v[0].kind == LS_VAL_INT ? (float)in->v[0].i
                                                 : in->v[0].f;
    if (db < 0.0f || db > 50.0f) return LS_ACT_BADARG;
    lakeshark_fm_set_gain((int)(db * 10.0f + 0.5f));
    out->kind = LS_VAL_FLOAT;
    out->f = lakeshark_fm_gain_tenths() / 10.0f;
    return LS_ACT_OK;
}

static ls_act_status_t a_fm_sql(const ls_args_t *in, ls_val_t *out)
{
    const float v = in->v[0].kind == LS_VAL_INT ? (float)in->v[0].i
                                                : in->v[0].f;
    if (v < 0.0f || v > 100.0f) return LS_ACT_BADARG;
    lakeshark_fm_set_squelch((int)(v + 0.5f));
    out->kind = LS_VAL_FLOAT;
    out->f = (float)lakeshark_fm_squelch_get();
    return LS_ACT_OK;
}

static ls_act_status_t a_p25_gain(const ls_args_t *in, ls_val_t *out)
{
    const float db = in->v[0].kind == LS_VAL_INT ? (float)in->v[0].i
                                                 : in->v[0].f;
    if (db < 0.0f || db > 50.0f) return LS_ACT_BADARG;
    /* Not p25_request_gain: that moves the receiver without saving, so a gain
       set here was silently reverted to the stored one on the next entry. */
    lakeshark_p25_set_gain((int)(db * 10.0f + 0.5f));
    out->kind = LS_VAL_FLOAT;
    out->f = lakeshark_p25_gain_tenths() / 10.0f;
    return LS_ACT_OK;
}

static ls_act_status_t a_p25_lriq(const ls_args_t *in, ls_val_t *out)
{
    if (in->v[0].i < 0 || in->v[0].i > 1) return LS_ACT_BADARG;
    if (!p25_lr_iq_select(in->v[0].i != 0)) return LS_ACT_BADARG;
    out->kind = LS_VAL_INT; out->i = P25.lr_iq_requested;
    return LS_ACT_OK;
}

static ls_act_status_t a_audio_volume(const ls_args_t *in, ls_val_t *out)
{
    int v = (int)in->v[0].i;
    if (v < 0 || v > 100) return LS_ACT_BADARG;
    audio_volume_set(v);
    out->kind = LS_VAL_INT; out->i = audio_volume_get();
    return LS_ACT_OK;
}

/* ---- mesh -------------------------------------------------------------- */

static ls_act_status_t a_mesh_start(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    if (ls_mesh_running()) { ls_mesh_set_tx(false); out->kind = LS_VAL_BOOL; out->i = 1; return LS_ACT_OK; }
    esp_err_t err = ls_mesh_start();
    if (err == ESP_ERR_NOT_SUPPORTED) return LS_ACT_UNAVAILABLE;
    if (err != ESP_OK) return LS_ACT_FAILED;
    out->kind = LS_VAL_BOOL; out->i = 1;
    return LS_ACT_OK;
}

static ls_act_status_t a_mesh_send(const ls_args_t *in, ls_val_t *out)
{
    if (!ls_mesh_running()) return LS_ACT_UNAVAILABLE;
    const char *text = in->v[0].s;
    if (!text || !*text) return LS_ACT_BADARG;
    esp_err_t err = ls_mesh_send_text(text);
    if (err == ESP_ERR_NOT_ALLOWED) return LS_ACT_DENIED;
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE) return LS_ACT_BADARG;
    if (err != ESP_OK) return LS_ACT_FAILED;
    out->kind = LS_VAL_BOOL; out->i = 1;
    return LS_ACT_OK;
}

static ls_act_status_t a_mesh_name(const ls_args_t *in, ls_val_t *out)
{
    esp_err_t err = ls_mesh_set_name(in->v[0].s);
    if (err == ESP_ERR_INVALID_ARG) return LS_ACT_BADARG;
    if (err != ESP_OK) return LS_ACT_FAILED;
    out->kind = LS_VAL_TEXT; out->s = ls_mesh_name();
    return LS_ACT_OK;
}

static ls_act_status_t a_mesh_advert(const ls_args_t *in, ls_val_t *out)
{
    (void)in;
    if (!ls_mesh_running()) return LS_ACT_UNAVAILABLE;
    esp_err_t err = ls_mesh_advertise();
    if (err == ESP_ERR_NOT_ALLOWED) return LS_ACT_DENIED;
    if (err != ESP_OK) return LS_ACT_FAILED;
    out->kind = LS_VAL_BOOL; out->i = 1;
    return LS_ACT_OK;
}

extern bool ls_lap_system_dissect(int, uint32_t) __attribute__((weak));
static ls_act_status_t a_signal_capture(const ls_args_t *in, ls_val_t *out)
{
    const int64_t hz = in->v[0].i;
    if (hz <= 0 || hz > UINT32_MAX) return LS_ACT_BADARG;
    if (ls_lap_system_dissect && ls_lap_system_dissect(LAP_DISSECT_CAPTURE_ACTION, (uint32_t)hz))
        return LS_ACT_OK;
    out->kind = LS_VAL_TEXT;
    out->s = "DISSECT is unavailable";
    return LS_ACT_UNAVAILABLE;
}

void ls_action_register_builtin(void)
{
    static bool done;
    if (done) return;
    done = true;

    ls_action_register("signal.capture", "i", LS_CAP_UI | LS_CAP_TUNE, a_signal_capture,
                       "Open DISSECT for one receive-only capture at a frequency in Hz");

    ls_action_register("gps.on",         "b", LS_CAP_POWER, a_gps_on,
                       LS_TEXT(t_ls_action_builtin_bring_the_gps_receiver, "bring the GPS receiver up or take it down"));
    ls_action_register("track.rec",      "b", LS_CAP_STORE, a_track_rec,
                       LS_TEXT(t_ls_action_builtin_record_where_this_unit, "record where this unit goes, onto the card"));

    ls_action_register("map.home", "", LS_CAP_TUNE | LS_CAP_POWER, a_map_home,
                       LS_TEXT(t_ls_action_builtin_set_home_from_gps, "Set home from GPS or the map center"));
    ls_action_register("map.zoom",       "i", LS_CAP_TUNE, a_map_zoom,
                       LS_TEXT(t_ls_action_builtin_zoom_in_or_out, "zoom in or out by n steps"));
    ls_action_register("map.follow", "", LS_CAP_TUNE | LS_CAP_POWER, a_map_follow,
                       LS_TEXT(t_ls_action_builtin_toggle_live_gps_following, "toggle live GPS following; manual pan cancels it"));
    ls_action_register("maps.state.get","s",LS_CAP_STORE,a_maps_get,LS_TEXT(t_ls_action_builtin_download_a_whole_state, "download a whole state"));
    ls_action_register("maps.state.remove","s",LS_CAP_STORE,a_maps_remove,LS_TEXT(t_ls_action_builtin_remove_a_state_retaining, "remove a state, retaining shared cells"));
    ls_action_register("maps.refresh","",LS_CAP_STORE,a_maps_refresh,LS_TEXT(t_ls_action_builtin_refresh_map_catalog_and, "refresh map catalog and states"));
    ls_action_register("map.here",       "",  LS_CAP_TUNE, a_map_here,
                       LS_TEXT(t_ls_action_builtin_centre_on_the_gps, "centre on the GPS fix"));
    ls_action_register("map.reload",     "",  LS_CAP_TUNE, a_map_reload,
                       LS_TEXT(t_ls_action_builtin_look_for_a_pmtiles, "look for a .pmtiles archive on the card again"));

    ls_action_register("ui.screen",      "i", LS_CAP_UI,   a_ui_screen,
                       LS_TEXT(t_ls_action_builtin_show_screen_by_index, "show screen by index"));
    ls_action_register("ui.next",        "",  LS_CAP_UI,   a_ui_next,
                       "next screen");
    ls_action_register("ui.prev",        "",  LS_CAP_UI,   a_ui_prev,
                       "previous screen");
    ls_action_register("store.open",     "s", LS_CAP_READ, a_store_open,
                       "STORE at an app's card (its id), or the list");

    ls_action_register("wf.palette",     "i", LS_CAP_UI,   a_wf_palette,
                       LS_TEXT(t_ls_action_builtin_0_heat_1_ice, "0 heat, 1 ice, 2 phosphor, 3 neon"));
    ls_action_register("wf.split",       "i", LS_CAP_UI,   a_wf_split,
                       LS_TEXT(t_ls_action_builtin_spectrum_s_share_of, "spectrum's share of the pane: 0,25,50,75,100"));
    ls_action_register("wf.range",       "i", LS_CAP_UI,   a_wf_range,
                       LS_TEXT(t_ls_action_builtin_contrast_window_4_16, "contrast window, 4..16 sixteenths"));
    ls_action_register("wf.ref",         "i", LS_CAP_UI,   a_wf_ref,
                       LS_TEXT(t_ls_action_builtin_reference_shift_8_8, "reference shift, -8..8 sixteenths"));
    ls_action_register("wf.grain",       "i", LS_CAP_UI,   a_wf_grain,
                       "0 pixel, 1 ascii, 2 dense, 3 bars, 4 smooth");
    ls_action_register("wf.pause",       "b", LS_CAP_UI,   a_wf_pause,
                       "freeze the history");
    ls_action_register("wf.peak",        "b", LS_CAP_UI,   a_wf_peak,
                       LS_TEXT(t_ls_action_builtin_spectrum_keeps_a_decaying, "spectrum keeps a decaying maximum"));

    ls_action_register("fm.broadcast", "s", LS_CAP_TUNE, a_fm_broadcast,
                       "search stop status hitN memN ps pty text pilot errors 50 75 source lr radio");
    ls_action_register("fm.freq",        "f", LS_CAP_TUNE, a_fm_freq,
                       "tune FM, MHz");
    ls_action_register("fm.freq_hz",     "i", LS_CAP_TUNE, a_fm_freq_hz,
                       "tune FM, Hz");
    ls_action_register("fm.submode",     "s", LS_CAP_TUNE, a_fm_submode,
                       LS_TEXT(t_ls_action_builtin_listen_scan_pocsag_acars, "listen|scan|pocsag|acars|flex|wfm|am|same|aprs|ais"));
    ls_action_register("fm.rx",          "s", LS_CAP_TUNE, a_fm_rx,
                       "receive mode: nfm wfm am sam usb lsb cw cw-l dsb");
    ls_action_register("p25.freq",       "f", LS_CAP_TUNE, a_p25_freq,
                       "tune P25, MHz");
    ls_action_register("p25.tune",       "",  LS_CAP_TUNE, a_p25_tune,
                       LS_TEXT(t_ls_action_builtin_open_the_keypad_to, "open the keypad to type a P25 frequency"));
    ls_action_register("fm.tune",        "",  LS_CAP_TUNE, a_fm_tune,
                       LS_TEXT(t_ls_action_builtin_open_the_keypad_to_2, "open the keypad to type an FM frequency"));
    if (ls_gain_command) ls_action_register("rx.gain", "s", LS_CAP_TUNE, a_rx_gain,
                                            "receiver gain by step, level and noise");
    ls_action_register("p25.gain",       "f", LS_CAP_TUNE, a_p25_gain,
                       "front end gain, dB");
    ls_action_register("p25.lriq", "i", LS_CAP_TUNE, a_p25_lriq, LS_TEXT(t_ls_action_builtin_lr2021_p25_iq_receive, "LR2021 P25 IQ receive (enabled only)"));
    ls_action_register("fm.gain",        "f", LS_CAP_TUNE, a_fm_gain,
                       "front end gain, dB");
    ls_action_register("fm.sql",         "f", LS_CAP_TUNE, a_fm_sql,
                       "receiver squelch, 0 open to 100 shut");
    ls_action_register("audio.volume",   "i", LS_CAP_TUNE, a_audio_volume,
                       "volume 0..100");

    ls_action_register("mesh.start",     "",  LS_CAP_TUNE, a_mesh_start,
                       LS_TEXT(t_ls_action_builtin_bring_meshcore_up_in, "bring MeshCore up in the background (receive only)"));

    ls_action_register("mesh.advert",    "",  LS_CAP_TX,   a_mesh_advert,
                       LS_TEXT(t_ls_action_builtin_flood_a_self_advert, "flood a self-advert - requires 'mesh tx on'"));
    /* Also LS_CAP_TX: putting text on the air is transmitting, and a user
       app cannot do it for the same reason it cannot advertise. */
    ls_action_register("mesh.send",      "s", LS_CAP_TX,   a_mesh_send,
                       LS_TEXT(t_ls_action_builtin_send_text_on_the, "send text on the public channel - requires 'mesh tx on'"));

    ls_action_register("mesh.name",      "s", LS_CAP_STORE, a_mesh_name,
                       LS_TEXT(t_ls_action_builtin_set_this_node_s, "set this node's name, persisted"));
}
