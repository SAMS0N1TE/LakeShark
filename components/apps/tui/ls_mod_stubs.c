/* What the firmware still calls in an app that now lives in a module
   (ls_mod.h): each of these is the app's own function, reached by name.

   LOADING: a console verb brings the module in (it is the user asking for
   the app). A poll - a live lamp, a hook on a sample path - never does: it
   answers "nothing" until the app has been opened once, which is also the
   truth, because nothing of the app runs before that. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES && __has_include("ls_mod_config.h")
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "esp_console.h"
#include "experiments/rs41_store.h"
#include "ls_experiments.h"
#include "ls_mod.h"
#include "ls_mod_config.h"
#include "ls_tui_screen.h"
#include "vdl2.h"

#define MOD_FN(mod, sym, load) LS_MOD_FN(mod, sym, load)
#define MOD_ABSENT(name) printf("%s: its app is not on the board yet (see 'mod')\n", name)

#ifdef LS_MOD_HAS_SUBGHZ
#include "ls_radio_select.h"
#include "ls_rec_replay.h"
extern const ls_tui_screen_t ls_scr_subghz;
bool ls_scr_subghz_open(int page) {
    bool (*f)(int) = MOD_FN("subghz", ls_scr_subghz_open, true);
    if (f) return f(page);
    /* Show the proxy's load/fetch status if the module is missing. */
    const int i = ls_tui_screen_index_of(&ls_scr_subghz);
    if (i < 0) return false;
    ls_tui_screen_show(i);
    return true;
}
bool ls_scr_subghz_listen(uint32_t hz, const char *mode) {
    bool (*f)(uint32_t, const char *) = MOD_FN("subghz", ls_scr_subghz_listen, true);
    return f && f(hz, mode);
}
bool ls_scr_subghz_listen_on(uint32_t hz, const char *mode, ls_rsel_radio_t radio) {
    bool (*f)(uint32_t, const char *, ls_rsel_radio_t) = MOD_FN("subghz", ls_scr_subghz_listen_on, true);
    return f && f(hz, mode, radio);
}
bool ls_scr_subghz_choose_source(ls_rsel_radio_t radio) {
    bool (*f)(ls_rsel_radio_t) = MOD_FN("subghz", ls_scr_subghz_choose_source, true);
    return f && f(radio);
}
void ls_scr_subghz_host(void (*radio)(void), void (*files)(void)) {
    void (*f)(void (*)(void), void (*)(void)) = MOD_FN("subghz", ls_scr_subghz_host, radio != NULL);
    if (f) f(radio, files);
}
bool ls_scr_rec_replay_file(const char *path, const subghz_file_t *file, const int32_t *edges) {
    bool (*f)(const char *, const subghz_file_t *, const int32_t *) = MOD_FN("subghz", ls_scr_rec_replay_file, true);
    return f && f(path, file, edges);
}
void ls_scr_subghz_show(int page) {
    void (*f)(int) = MOD_FN("subghz", ls_scr_subghz_show, true);
    if (f) f(page);
}
#endif

#ifdef LS_MOD_HAS_COMPASS
bool ls_scr_compass_console(int argc, char **argv) {
    bool (*f)(int, char **) = MOD_FN("compass", ls_scr_compass_console, true);
    if (!f) {
        MOD_ABSENT("find");
        return false;
    }
    return f(argc, argv);
}
/* FREQS and the waterfall hand LORA LABS a frequency: that opens the app. */
bool ls_scr_labs_tune_marker(uint32_t hz) {
    bool (*f)(uint32_t) = MOD_FN("compass", ls_scr_labs_tune_marker, true);
    return f && f(hz);
}
/* SWEEP (its own module) hands a device to FIND. Defined here, not weak in the
   SWEEP module, which would bind its own stub (-Bsymbolic). */
bool ls_sweep_find_target(const uint8_t *mac, uint8_t radio, const char *label) {
    bool (*f)(const uint8_t *, uint8_t, const char *) = MOD_FN("compass", ls_sweep_find_target, true);
    return f && f(mac, radio, label);
}
#endif

#ifdef LS_MOD_HAS_PINS
/* The user pin map (PINS, lap_pin_*). An app's call or the LoRa port's header
   switch brings the module in, which reads pins.txt (its init); closing an app
   that never used a pin, or a boot, does not. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_pins.h"
#define PIN_FN(sym) MOD_FN("pins", sym, true)
void ls_lap_pins_boot(void) {} /* the module's init reads the map when it loads */
int ls_upin_get(int role) {
    int (*f)(int) = PIN_FN(ls_upin_get);
    return f ? f(role) : LS_UPIN_NONE;
}
void ls_lap_pins_end(void) {
    void (*f)(void) = MOD_FN("pins", ls_lap_pins_end, false);
    if (f) f();
}
void ls_lap_pins_note(const char *roles, char *out, size_t n) {
    void (*f)(const char *, char *, size_t) = PIN_FN(ls_lap_pins_note);
    out[0] = 0;
    if (f) f(roles, out, n);
    else if (roles[0]) snprintf(out, n, "PINS is not on the board yet: the pin map cannot be read.");
}
#define PIN_CALL(sym, ret, params, args)                     \
    ret sym params {                                         \
        ret(*f) params = PIN_FN(sym);                        \
        return f ? f args : LAP_PIN_ENOTSUP;                 \
    }
PIN_CALL(lap_pin_get, int, (const char *role), (role))
PIN_CALL(lap_pin_mode, int, (const char *role, int mode), (role, mode))
PIN_CALL(lap_pin_write, int, (const char *role, int level), (role, level))
PIN_CALL(lap_pin_read, int, (const char *role), (role))
PIN_CALL(lap_pin_pwm, int, (const char *role, uint32_t hz, uint16_t duty), (role, hz, duty))
PIN_CALL(lap_pin_adc, int, (const char *role), (role))
PIN_CALL(lap_pin_i2c_open, int, (const char *bus, uint32_t hz), (bus, hz))
PIN_CALL(lap_pin_i2c_xfer, int, (int h, uint8_t addr, const void *tx, size_t tn, void *rx, size_t rn), (h, addr, tx, tn, rx, rn))
PIN_CALL(lap_pin_i2c_close, int, (int h), (h))
PIN_CALL(lap_pin_uart_open, int, (const char *port, uint32_t baud), (port, baud))
PIN_CALL(lap_pin_uart_write, int, (int h, const void *data, size_t len), (h, data, len))
PIN_CALL(lap_pin_uart_read, int, (int h, void *buf, size_t cap), (h, buf, cap))
PIN_CALL(lap_pin_uart_close, int, (int h), (h))
#endif

#ifdef LS_MOD_HAS_EXPERIMENTS
void ls_exp_register_builtin(void) {} /* the module's init does it when it loads */
int ls_exp_console(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("experiments", ls_exp_console, true);
    if (!f) {
        MOD_ABSENT("exp");
        return 1;
    }
    return f(argc, argv);
}
int ls_meters_command(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("experiments", ls_meters_command, true);
    if (!f) {
        MOD_ABSENT("meters");
        return 1;
    }
    return f(argc, argv);
}
const ls_experiment_t *ls_exp_running(void) {
    const ls_experiment_t *(*f)(void) = MOD_FN("experiments", ls_exp_running, false);
    return f ? f() : NULL;
}
/* MAP's sonde layer: there are no flights before the experiment has run. */
bool rs41_show_map(void) {
    bool (*f)(void) = MOD_FN("experiments", rs41_show_map, false);
    return f && f();
}
bool rs41_store_copy(int slot, rs41_sonde_t *out, int64_t now) {
    bool (*f)(int, rs41_sonde_t *, int64_t) = MOD_FN("experiments", rs41_store_copy, false);
    return f && f(slot, out, now);
}
#endif

#ifdef LS_MOD_HAS_DIGI
static int digi_cmd(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("digi", digi_console_command, true);
    if (!f) {
        MOD_ABSENT("digi");
        return 1;
    }
    return f(argc, argv);
}
void digi_console_register(void) {
    const esp_console_cmd_t c = {
        .command = "digi",
        .help = "Digital modes (FT8, FT4, WSPR): status, start/stop, band, test source, selftest decode, WAV decode",
        .hint = "[status|start|stop|mode|band|test|selftest|wav|log|trim|lag|clear]",
        .func = &digi_cmd,
    };
    esp_console_cmd_register(&c);
}
bool digi_running(void) {
    bool (*f)(void) = MOD_FN("digi", digi_running, false);
    return f && f();
}
/* FM's audio tap: nothing wants audio until DIGI has been opened. */
bool digi_sink_wanted(void) {
    bool (*f)(void) = MOD_FN("digi", digi_sink_wanted, false);
    return f && f();
}
void digi_sink_push(const int16_t *pcm, int n, int rate_hz, uint64_t dial_hz) {
    void (*f)(const int16_t *, int, int, uint64_t) = MOD_FN("digi", digi_sink_push, false);
    if (f)
        f(pcm, n, rate_hz, dial_hz);
}
#endif

#ifdef LS_MOD_HAS_NXDN
#include "ls_nxdn_view.h"
#include "nxdn_app.h"
#include "nxdn_watch.h"
bool nxdn_watch_get(nxdn_watch_t *out) {
    bool (*f)(nxdn_watch_t *) = MOD_FN("nxdn", nxdn_watch_get, false);
    return f && f(out);
}
void nxdn_samples(const int16_t *samples, int count) {
    void (*f)(const int16_t *, int) = MOD_FN("nxdn", nxdn_samples, false);
    if (f)
        f(samples, count);
}
bool nxdn_view_draw(tui_surface *sf, tui_rect area, char *hint, size_t cap, bool voice, tui_rect *wf) {
    bool (*f)(tui_surface *, tui_rect, char *, size_t, bool, tui_rect *) = MOD_FN("nxdn", nxdn_view_draw, true);
    return f && f(sf, area, hint, cap, voice, wf);
}
#endif

#ifdef LS_MOD_HAS_TALK
#include "ls_audio_view.h"
#include "screens/main/fm_rds_view.h"
#include "screens/main/fm_same_view.h"
#include "screens/main/fm_sstv_view.h"
/* CALLS and MUSIC share a single history. Keep it with the receiver views
   so unloading MUSIC cannot strand the buffers while CALLS is open. */
void ls_audio_view_open(void) {
    void (*f)(void) = MOD_FN("talk", ls_audio_view_open, true);
    if (f) f();
}
void ls_audio_view_reset(void) {
    void (*f)(void) = MOD_FN("talk", ls_audio_view_reset, true);
    if (f) f();
}
void ls_audio_view_close(void) {
    void (*f)(void) = MOD_FN("talk", ls_audio_view_close, false);
    if (f) f();
}
void ls_audio_view_waterfall(const ls_audio_wf_opts_t *opts) {
    void (*f)(const ls_audio_wf_opts_t *) = MOD_FN("talk", ls_audio_view_waterfall, true);
    if (f) f(opts);
}
uint8_t ls_audio_view_color(int scheme, int level) {
    uint8_t (*f)(int, int) = MOD_FN("talk", ls_audio_view_color, true);
    return f ? f(scheme, level) : TUI_WHITE;
}
void ls_audio_view_draw(tui_surface *sf, tui_rect r, int mode, int scheme, int span, bool live) {
    void (*f)(tui_surface *, tui_rect, int, int, int, bool) = MOD_FN("talk", ls_audio_view_draw, true);
    if (f) f(sf, r, mode, scheme, span, live);
    else ls_safe_line(sf, r, r.y + r.h / 2, "AUDIO / TALK MODULE UNAVAILABLE", LS_ATTR_DIM);
}

const ls_opt_ctx_t *fm_wfm_settings(void) {
    const ls_opt_ctx_t *(*f)(void) = MOD_FN("talk", fm_wfm_settings, true);
    return f ? f() : NULL;
}
void fm_rds_draw(tui_surface *sf, tui_rect r) {
    void (*f)(tui_surface *, tui_rect) = MOD_FN("talk", fm_rds_draw, true);
    if (f) f(sf, r);
    else ls_safe_line(sf, r, r.y + r.h / 2, "RDS / TALK MODULE UNAVAILABLE", LS_ATTR_DIM);
}
void fm_rds_glass_line(char *out, int n) {
    void (*f)(char *, int) = MOD_FN("talk", fm_rds_glass_line, true);
    if (f) f(out, n);
    else if (n > 0) out[0] = 0;
}
void fm_rds_station(char *out, int n) {
    void (*f)(char *, int) = MOD_FN("talk", fm_rds_station, true);
    if (f) f(out, n);
    else if (n > 0) out[0] = 0;
}
bool fm_rds_stereo(void) {
    bool (*f)(void) = MOD_FN("talk", fm_rds_stereo, true);
    return f && f();
}
bool fm_rds_synced(void) {
    bool (*f)(void) = MOD_FN("talk", fm_rds_synced, true);
    return f && f();
}

const ls_opt_ctx_t *fm_same_settings(void) {
    const ls_opt_ctx_t *(*f)(void) = MOD_FN("talk", fm_same_settings, true);
    return f ? f() : NULL;
}
void fm_same_enter(void) {
    void (*f)(void) = MOD_FN("talk", fm_same_enter, true);
    if (f) f();
}
void fm_same_draw(tui_surface *sf, tui_rect r) {
    void (*f)(tui_surface *, tui_rect) = MOD_FN("talk", fm_same_draw, true);
    if (f) f(sf, r);
    else ls_safe_line(sf, r, r.y + r.h / 2, "SAME / TALK MODULE UNAVAILABLE", LS_ATTR_DIM);
}
bool fm_same_key(ls_tk_t k, char ch) {
    bool (*f)(ls_tk_t, char) = MOD_FN("talk", fm_same_key, false);
    return f && f(k, ch);
}
bool fm_same_touch(int col, int row) {
    bool (*f)(int, int) = MOD_FN("talk", fm_same_touch, false);
    return f && f(col, row);
}
bool fm_same_swipe(int dx) {
    bool (*f)(int) = MOD_FN("talk", fm_same_swipe, false);
    return f && f(dx);
}
tui_rect fm_same_free(void) {
    tui_rect (*f)(void) = MOD_FN("talk", fm_same_free, false);
    return f ? f() : tui_rect_make(0, 0, 0, 0);
}

void fm_sstv_draw(tui_surface *sf, tui_rect r, uint32_t dial_hz, bool deaf) {
    void (*f)(tui_surface *, tui_rect, uint32_t, bool) = MOD_FN("talk", fm_sstv_draw, true);
    if (f) f(sf, r, dial_hz, deaf);
    else ls_safe_line(sf, r, r.y + r.h / 2, "SSTV / TALK MODULE UNAVAILABLE", LS_ATTR_DIM);
}
bool fm_sstv_touch(int col, int row, uint32_t *hz, bool *usb) {
    bool (*f)(int, int, uint32_t *, bool *) = MOD_FN("talk", fm_sstv_touch, false);
    return f && f(col, row, hz, usb);
}
void fm_sstv_view_idle(void) {
    void (*f)(void) = MOD_FN("talk", fm_sstv_view_idle, false);
    if (f) f();
}
int fm_sstv_opt_get(const ls_opt_t *o) {
    int (*f)(const ls_opt_t *) = MOD_FN("talk", fm_sstv_opt_get, true);
    return f ? f(o) : 0;
}
void fm_sstv_opt_set(const ls_opt_t *o, int v) {
    void (*f)(const ls_opt_t *, int) = MOD_FN("talk", fm_sstv_opt_set, true);
    if (f) f(o, v);
}

#include "screens/main/fm_ais_view.h"
const ls_opt_ctx_t * fm_ais_settings(void) {
    const ls_opt_ctx_t * (*f)(void) = MOD_FN("talk", fm_ais_settings, true);
    return f ? f() : NULL;
}
void fm_ais_draw(tui_surface *sf, tui_rect r) {
    void (*f)(tui_surface *, tui_rect) = MOD_FN("talk", fm_ais_draw, true);
    if (f) f(sf, r);
    else tui_put_str(sf, r, r.x, r.y, "AIS / TALK MODULE UNAVAILABLE", TUI_ATTR(TUI_YELLOW, TUI_BLACK));
}
bool fm_ais_key(ls_tk_t k, char ch) {
    bool (*f)(ls_tk_t, char) = MOD_FN("talk", fm_ais_key, false);
    return f && f(k, ch);
}
bool fm_ais_touch(int col, int row) {
    bool (*f)(int, int) = MOD_FN("talk", fm_ais_touch, false);
    return f && f(col, row);
}
bool fm_ais_swipe(int dx) {
    bool (*f)(int) = MOD_FN("talk", fm_ais_swipe, false);
    return f && f(dx);
}
tui_rect fm_ais_free(void) {
    tui_rect (*f)(void) = MOD_FN("talk", fm_ais_free, false);
    return f ? f() : tui_rect_make(0, 0, 0, 0);
}
#include "screens/main/fm_aprs_view.h"
const ls_opt_ctx_t * fm_aprs_settings(void) {
    const ls_opt_ctx_t * (*f)(void) = MOD_FN("talk", fm_aprs_settings, true);
    return f ? f() : NULL;
}
void fm_aprs_draw(tui_surface *sf, tui_rect r) {
    void (*f)(tui_surface *, tui_rect) = MOD_FN("talk", fm_aprs_draw, true);
    if (f) f(sf, r);
    else tui_put_str(sf, r, r.x, r.y, "APRS / TALK MODULE UNAVAILABLE", TUI_ATTR(TUI_YELLOW, TUI_BLACK));
}
bool fm_aprs_key(ls_tk_t k, char ch) {
    bool (*f)(ls_tk_t, char) = MOD_FN("talk", fm_aprs_key, false);
    return f && f(k, ch);
}
bool fm_aprs_touch(int col, int row) {
    bool (*f)(int, int) = MOD_FN("talk", fm_aprs_touch, false);
    return f && f(col, row);
}
bool fm_aprs_swipe(int dx) {
    bool (*f)(int) = MOD_FN("talk", fm_aprs_swipe, false);
    return f && f(dx);
}
tui_rect fm_aprs_free(void) {
    tui_rect (*f)(void) = MOD_FN("talk", fm_aprs_free, false);
    return f ? f() : tui_rect_make(0, 0, 0, 0);
}
#include "ls_talk_view.h"
bool ls_talk_draw(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask) {
    bool (*f)(tui_surface *, tui_rect, const ls_talk_ask_t *) = MOD_FN("talk", ls_talk_draw, true);
    return f && f(sf, r, ask);
}
bool ls_talk_key(ls_tk_t k, char ch, const ls_talk_ask_t *ask) {
    bool (*f)(ls_tk_t, char, const ls_talk_ask_t *) = MOD_FN("talk", ls_talk_key, false);
    return f && f(k, ch, ask);
}
bool ls_talk_touch(int col, int row, const ls_talk_ask_t *ask) {
    bool (*f)(int, int, const ls_talk_ask_t *) = MOD_FN("talk", ls_talk_touch, false);
    return f && f(col, row, ask);
}
int ls_talk_site(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask) {
    int (*f)(tui_surface *, tui_rect, const ls_talk_ask_t *) = MOD_FN("talk", ls_talk_site, true);
    return f ? f(sf, r, ask) : 0;
}
int ls_talk_slots(tui_surface *sf, tui_rect r, const void *watch, const void *filter, unsigned sel) {
    int (*f)(tui_surface *, tui_rect, const void *, const void *, unsigned) = MOD_FN("talk", ls_talk_slots, true);
    return f ? f(sf, r, watch, filter, sel) : 0;
}
#include "ls_vdl2_view.h"
int ls_vdl2_draw(tui_surface *sf, tui_rect r) {
    int (*f)(tui_surface *, tui_rect) = MOD_FN("talk", ls_vdl2_draw, true);
    return f ? f(sf, r) : 0;
}
#include "ls_pager_view.h"
bool ls_pager_draw(tui_surface *sf, tui_rect r) {
    bool (*f)(tui_surface *, tui_rect) = MOD_FN("talk", ls_pager_draw, true);
    return f && f(sf, r);
}
bool ls_pager_key(ls_tk_t k, char ch) {
    bool (*f)(ls_tk_t, char) = MOD_FN("talk", ls_pager_key, false);
    return f && f(k, ch);
}
bool ls_pager_touch(int col, int row) {
    bool (*f)(int, int) = MOD_FN("talk", ls_pager_touch, false);
    return f && f(col, row);
}
uint32_t ls_talk_picked(void) {
    uint32_t (*f)(void) = MOD_FN("talk", ls_talk_picked, false);
    return f ? f() : 0;
}
void ls_talk_lane(tui_surface *sf, tui_rect r, unsigned sys, int slot, uint32_t span_ms) {
    void (*f)(tui_surface *, tui_rect, unsigned, int, uint32_t) = MOD_FN("talk", ls_talk_lane, false);
    if (f) f(sf, r, sys, slot, span_ms);
}
#endif

#ifdef LS_MOD_HAS_LINKVIEW
#include "ls_link_view.h"
bool ls_link_feed(const ls_wireless_snapshot_t *v) {
    bool (*f)(const ls_wireless_snapshot_t *) = MOD_FN("linkview", ls_link_feed, true);
    return f && f(v);
}
void ls_link_air(tui_surface *sf, tui_rect r, const ls_wireless_snapshot_t *v, int selected) {
    void (*f)(tui_surface *, tui_rect, const ls_wireless_snapshot_t *, int) = MOD_FN("linkview", ls_link_air, false);
    if (f) f(sf, r, v, selected);
}
void ls_link_trend(tui_surface *sf, tui_rect r, const ls_wireless_snapshot_t *v, int selected) {
    void (*f)(tui_surface *, tui_rect, const ls_wireless_snapshot_t *, int) = MOD_FN("linkview", ls_link_trend, false);
    if (f) f(sf, r, v, selected);
}
int ls_link_air_touch(int col, int row) {
    int (*f)(int, int) = MOD_FN("linkview", ls_link_air_touch, false);
    return f ? f(col, row) : -1;
}
void ls_link_ble(tui_surface *sf, tui_rect r, const ls_link_ble_t *b) {
    void (*f)(tui_surface *, tui_rect, const ls_link_ble_t *) = MOD_FN("linkview", ls_link_ble, false);
    if (f) f(sf, r, b);
}
ls_link_act_t ls_link_ble_touch(int col, int row, uint32_t *hid) {
    ls_link_act_t (*f)(int, int, uint32_t *) = MOD_FN("linkview", ls_link_ble_touch, false);
    return f ? f(col, row, hid) : LS_LINK_NOTHING;
}
bool ls_link_ble_key(int k) {
    bool (*f)(int) = MOD_FN("linkview", ls_link_ble_key, false);
    return f && f(k);
}
void ls_link_doors(tui_surface *sf, tui_rect r, const ls_rterm_status_t *st, const char *ip) {
    void (*f)(tui_surface *, tui_rect, const ls_rterm_status_t *, const char *) = MOD_FN("linkview", ls_link_doors, false);
    if (f) f(sf, r, st, ip);
}
int ls_link_doors_touch(int col, int row) {
    int (*f)(int, int) = MOD_FN("linkview", ls_link_doors_touch, false);
    return f ? f(col, row) : -1;
}
#endif

#ifdef LS_MOD_HAS_TILES
#include "ls_tiles.h"
/* MAP coverage and laptop receive only inspect a catalog already opened by
   TILES. Polling or receiving a file does not load the screen module. */
bool ls_tiles_snapshot(ls_tiles_catalog *out) {
    bool (*f)(ls_tiles_catalog *) = ls_mod_sym("tiles", "ls_tiles_snapshot", false);
    if (f) return f(out);
    out->count = 0;
    out->busy = false;
    return true;
}
void ls_tiles_expected(const char *file, char sha[65], uint64_t *bytes) {
    void (*f)(const char *, char *, uint64_t *) = ls_mod_sym("tiles", "ls_tiles_expected", false);
    if (f) f(file, sha, bytes);
    else { sha[0] = 0; *bytes = 0; }
}
void ls_tiles_diagnostics(void) {
    void (*f)(void) = MOD_FN("tiles", ls_tiles_diagnostics, true);
    if (f) f();
    else MOD_ABSENT("TILES");
}
/* MAP's place search draws the TILES globe behind its progress. */
void ls_tiles_search_globe(tui_surface *sf, tui_rect a, float progress, double lat, double lon) {
    void (*f)(tui_surface *, tui_rect, float, double, double) = MOD_FN("tiles", ls_tiles_search_globe, true);
    if (f)
        f(sf, a, progress, lat, lon);
}
#endif

#ifdef LS_MOD_HAS_CELL
#include "ls_action.h"
#include "ls_value.h"
#include "cell_iq.h"
#include "cell_look.h"
#include "lte_upsample.h"
#include "cell_c6.h"
/* The monitor loads the decoder before asking for the receiver. The registry
   keeps only firmware callbacks, so a routine cannot hold a stale pointer. */
#define CELL_FN(sym, load) ls_mod_hold_sym("cell", #sym, load)
static bool cell_value(const char *name, ls_val_t *out) {
    ls_val_fn fn = ls_mod_hold_sym("cell", name, false);
    if (!fn) return false;
    const bool ok = fn(out);
    ls_mod_drop("cell");
    return ok;
}
static bool cell_busy(ls_val_t *out) { return cell_value("ls_cell_value_busy",out); }
static bool cell_changed(ls_val_t *out) { return cell_value("ls_cell_value_changed",out); }
static bool cell_frequency(ls_val_t *out) { return cell_value("ls_cell_value_frequency",out); }
static ls_act_status_t cell_action(const char *name,const ls_args_t *in,ls_val_t *out) {
    ls_act_status_t (*fn)(const ls_args_t *,ls_val_t *) = ls_mod_hold_sym("cell",name,false);
    if (!fn) return LS_ACT_BUSY;
    const ls_act_status_t result = fn(in,out);
    ls_mod_drop("cell");
    return result;
}
static ls_act_status_t cell_start(const ls_args_t *in,ls_val_t *out) { return cell_action("ls_cell_action_start",in,out); }
static ls_act_status_t cell_stop(const ls_args_t *in,ls_val_t *out) { return cell_action("ls_cell_action_stop",in,out); }
void ls_cell_publish(void) {
    ls_value_publish("cell.busy","",cell_busy);
    ls_value_publish("cell.changed_bins","bins",cell_changed);
    ls_value_publish("cell.frequency","MHz",cell_frequency);
    ls_action_register("cell.start","",LS_CAP_TUNE,cell_start,"Start the visible CELL WATCH mode");
    ls_action_register("cell.stop","",LS_CAP_TUNE,cell_stop,"Stop CELL WATCH searches");
}
const char *cell_c6_scan(uint32_t only, const cell_c6_io_t *io) {
    const char *(*f)(uint32_t,const cell_c6_io_t *) = CELL_FN(cell_c6_scan, false);
    if (!f) return "C6 decoder unavailable";
    const char *result = f(only,io);   /* the monitor keeps CELL until it copies the text */
    ls_mod_drop("cell");
    return result;
}
size_t cell_look_workspace_size(uint32_t rate) {
    size_t (*f)(uint32_t) = CELL_FN(cell_look_workspace_size, true);
    if (!f) return 0;
    const size_t size = f(rate);
    ls_mod_drop("cell");
    return size;
}
bool cell_look(const uint8_t *iq, size_t samples, uint32_t rate, uint32_t hz, unsigned duplex, int cfo_centre,
               int cfo_span, void *workspace, cell_look_memory_t *memory, const cell_look_io_t *io, cell_look_t *out) {
    bool (*f)(const uint8_t *, size_t, uint32_t, uint32_t, unsigned, int, int, void *, cell_look_memory_t *,
              const cell_look_io_t *, cell_look_t *) = CELL_FN(cell_look, false);
    if (f) {
        const bool ok = f(iq,samples,rate,hz,duplex,cfo_centre,cfo_span,workspace,memory,io,out);
        ls_mod_drop("cell");
        return ok;
    }
    memset(out, 0, sizeof(*out));
    return false;
}
bool cell_look_rtl_name(const cell_rtl_name_io_t *io, uint32_t hz, int pci, int cfo, bool tdd,
                        void *workspace, cell_look_t *out) {
    bool (*f)(const cell_rtl_name_io_t *, uint32_t, int, int, bool, void *, cell_look_t *) =
        MOD_FN("cell", cell_look_rtl_name, false);
    return f && f(io,hz,pci,cfo,tdd,workspace,out);
}
size_t lte_upsample_workspace_size(void) {
    size_t (*f)(void) = CELL_FN(lte_upsample_workspace_size, false);
    if (!f) return 0;
    const size_t size = f();
    ls_mod_drop("cell");
    return size;
}
size_t lte_upsample_s8(const int8_t *input, size_t pairs, uint8_t *output, size_t capacity, void *workspace, float *dbfs,
                       lte_sync_yield_fn yield, void *arg) {
    size_t (*f)(const int8_t *, size_t, uint8_t *, size_t, void *, float *, lte_sync_yield_fn, void *) =
        CELL_FN(lte_upsample_s8, false);
    if (!f) return 0;
    const size_t count = f(input,pairs,output,capacity,workspace,dbfs,yield,arg);
    ls_mod_drop("cell");
    return count;
}
void cell_iq_get_status(cell_iq_status_t *out) {
    void (*f)(cell_iq_status_t *) = CELL_FN(cell_iq_get_status, false);
    if (f) { f(out); ls_mod_drop("cell"); }
    else memset(out, 0, sizeof(*out));      /* no capture ever ran */
}
void cell_iq_stop(void) {
    void (*f)(void) = CELL_FN(cell_iq_stop, false);
    if (f) { f(); ls_mod_drop("cell"); }
}
int cell_iq_command(int argc, char **argv) {
    int (*f)(int, char **) = CELL_FN(cell_iq_command, true);
    if (f) { const int rc = f(argc,argv); ls_mod_drop("cell"); return rc; }
    MOD_ABSENT("celliq");
    return 1;
}
#undef CELL_FN
#endif

#ifdef LS_MOD_HAS_NOTES
void ls_scr_journal_rec_view(void) {
    void (*view)(void) = MOD_FN("notes", ls_scr_journal_rec_view, true);
    if (view) view();
}
#endif

#ifdef LS_MOD_HAS_FILES
bool ls_scr_files_show_path(const char *path, void (*on_return)(void)) {
    bool (*f)(const char *, void (*)(void)) = MOD_FN("files", ls_scr_files_show_path, true);
    return f && f(path, on_return);
}
#endif

#ifdef LS_MOD_HAS_MUSIC
bool ls_scr_music_play_file(const char *path) {
    bool (*f)(const char *) = MOD_FN("music", ls_scr_music_play_file, true);
    return f && f(path);
}
#include "../../chmorgan__esp-audio-player/codecs/ls_decode.h"
/* MP3, FLAC and Ogg: the player and the overview ask for them only for a file
   that is not a WAV, and only MUSIC (FILES opens one through it) plays such a
   file, so this never loads anything; a call replay is a WAV. */
const ls_decode_codecs_t *ls_decode_codecs(void) {
    const ls_decode_codecs_t *(*f)(void) = MOD_FN("music", ls_decode_codecs, false);
    return f ? f() : NULL;
}
#endif

#ifdef LS_MOD_HAS_WARDRIVE
/* HOME's lamp: a drive can only be running once the app has been opened. */
bool ls_wardrive_running(void) {
    bool (*f)(void) = MOD_FN("wardrive", ls_wardrive_running, false);
    return f && f();
}
#endif

#ifdef LS_MOD_HAS_DRONES
#include "ls_rid_ui.h"
bool ls_rid_notice(ls_notice_t *out) {
    bool (*f)(ls_notice_t *) = MOD_FN("drones", ls_rid_notice, false);
    return f && f(out);
}
#endif

#ifdef LS_MOD_HAS_PACKS
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "core/ls_mem_plain.h"
#include "ls_store.h"

EXT_RAM_BSS_ATTR ls_store_app_t ls_store_apps[LS_STORE_MAX];
LS_PLAIN_STATIC(ls_store_apps);

/* The scheduler's semaphore storage stays in internal RAM. The console and
   the screen use the same pair, even if PACKS was unloaded between visits. */
SemaphoreHandle_t ls_store_mutex, ls_store_wake;
static StaticSemaphore_t store_mutex_buf, store_wake_buf;
static int store_cmd(int argc, char **argv) {
    int (*f)(int, char **) = ls_mod_hold_sym("packs", "ls_store_console", true);
    if (!f) { MOD_ABSENT("store"); return 1; }
    const int result = f(argc, argv);
    ls_mod_drop("packs");
    return result;
}
void ls_store_console_register(void) {
    ls_store_mutex = xSemaphoreCreateMutexStatic(&store_mutex_buf);
    ls_store_wake = xSemaphoreCreateBinaryStatic(&store_wake_buf);
    const esp_console_cmd_t cmd = {.command = "store", .help = "App store: list|refresh|install <id>|update|remove <id>",
                                   .func = store_cmd};
    esp_console_cmd_register(&cmd);
}
bool ls_store_focus(const char *id) {
    bool (*f)(const char *) = ls_mod_hold_sym("packs", "ls_store_focus", true);
    if (!f) return false;
    ls_mod_used("packs");
    const bool ok = f(id);
    ls_mod_drop("packs");
    return ok;
}
#endif

#ifdef LS_MOD_HAS_XLATE
static int inbox_cmd(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("xlate", ls_inbox_console_command, true);
    if (!f) { MOD_ABSENT("inbox"); return 1; }
    return f(argc, argv);
}
void ls_inbox_console_register(void) {
    const esp_console_cmd_t c = {
        .command = "inbox",
        .help = "MESH inbox: list | show I | xl I|TEXT | read I|all | send I [MC|MT] TEXT",
        .func = &inbox_cmd,
    };
    esp_console_cmd_register(&c);
}
#endif

#ifdef LS_MOD_HAS_BRIDGE
#include <string.h>
#include "bridge/ls_bridge_run.h"
static int bridge_cmd(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("bridge", ls_bridge_console, true);
    if (!f) { MOD_ABSENT("bridge"); return 1; }
    return f(argc, argv);
}
void ls_bridge_console_register(void) {
    const esp_console_cmd_t c = {
        .command = "bridge",
        .help = "BRIDGE: relay one MESHTASTIC channel and one MeshCore channel; off at boot, arm each time",
        .hint = "[status|pair|unpair|arm|off]",
        .func = &bridge_cmd,
    };
    esp_console_cmd_register(&c);
}
void ls_bridge_tick(void) {
    void (*f)(void) = MOD_FN("bridge", ls_bridge_tick, false);
    if (f) f();
}
bool ls_bridge_status(ls_bridge_status_t *out) {
    bool (*f)(ls_bridge_status_t *) = MOD_FN("bridge", ls_bridge_status, false);
    if (f) return f(out);
    if (out) memset(out, 0, sizeof(*out));
    return false;
}
const char *ls_bridge_arm(bool on) {
    const char *(*f)(bool) = MOD_FN("bridge", ls_bridge_arm, on);
    if (!f) return on ? "the BRIDGE module is not on the board" : NULL;
    return f(on);
}
bool ls_bridge_pair(uint8_t mt_chan, uint8_t mc_chan, bool on) {
    bool (*f)(uint8_t, uint8_t, bool) = MOD_FN("bridge", ls_bridge_pair, true);
    return f && f(mt_chan, mc_chan, on);
}
bool ls_bridge_running(void) {
    bool (*f)(void) = MOD_FN("bridge", ls_bridge_running, false);
    return f && f();
}
const void *ls_bridge_options(void) {
    const void *(*f)(void) = MOD_FN("bridge", ls_bridge_options, true);
    return f ? f() : NULL;
}
#endif

#ifdef LS_MOD_HAS_PARTY
static int party_cmd(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("party", party_console_command, true);
    if (!f) { MOD_ABSENT("party"); return 1; }
    return f(argc, argv);
}
void party_console_register(void) {
    const esp_console_cmd_t c = {
        .command = "party",
        .help = "PARTY: join CODE | leave | status | voice send WAV | voice stats | file send PATH | file stats",
        .func = &party_cmd,
    };
    esp_console_cmd_register(&c);
}
/* HOME's lamp: a party can only be running once the app has been opened. */
bool ls_party_running(void) {
    bool (*f)(void) = MOD_FN("party", ls_party_running, false);
    return f && f();
}
#endif

#ifdef LS_MOD_HAS_RTLTCP
static int rtltcp_cmd(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("rtltcp", rtltcp_console_command, true);
    if (!f) { MOD_ABSENT("rtltcp"); return 1; }
    return f(argc, argv);
}
void rtltcp_console_register(void) {
    const esp_console_cmd_t c = { .command = "rtltcp", .help = "rtl_tcp server: on [port] [lr|rtl], off, source lr|rtl, only ADDRESS|any, log, status", .func = &rtltcp_cmd };
    esp_console_cmd_register(&c);
}
bool ls_rtltcp_running(void) {
    bool (*f)(void) = MOD_FN("rtltcp", ls_rtltcp_running, false);
    return f && f();
}
void rtltcp_stop(void) {
    void (*f)(void) = MOD_FN("rtltcp", rtltcp_stop, false);
    if (f) f();
}
#endif

#ifdef LS_MOD_HAS_ROUTINES
static int routine_cmd(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("routines", routine_console_command, true);
    if (!f) { MOD_ABSENT("routines"); return 1; }
    return f(argc, argv);
}
void routine_console_register(void) {
    const esp_console_cmd_t c = { .command = "routine", .help = "ROUTINES: list | on | off | show | fire | dry | log | new | place", .func = &routine_cmd };
    esp_console_cmd_register(&c);
}
bool ls_routines_running(void) {
    bool (*f)(void) = MOD_FN("routines", ls_routines_running, false);
    return f && f();
}
#endif

#ifdef LS_MOD_HAS_VDL2
size_t vdl2_size(void) {
    size_t (*f)(void) = MOD_FN("vdl2", vdl2_size, true);
    return f ? f() : 0;
}
vdl2_t *vdl2_init(void *mem, const vdl2_sink_t *sink) {
    vdl2_t *(*f)(void *, const vdl2_sink_t *) = MOD_FN("vdl2", vdl2_init, true);
    return f ? f(mem, sink) : NULL;
}
bool vdl2_set_rate(vdl2_t *v, uint32_t hz) {
    bool (*f)(vdl2_t *, uint32_t) = MOD_FN("vdl2", vdl2_set_rate, false);
    return f && f(v, hz);
}
void vdl2_reset(vdl2_t *v) {
    void (*f)(vdl2_t *) = MOD_FN("vdl2", vdl2_reset, false);
    if (f)
        f(v);
}
void vdl2_feed_u8(vdl2_t *v, const uint8_t *iq, size_t pairs) {
    void (*f)(vdl2_t *, const uint8_t *, size_t) = MOD_FN("vdl2", vdl2_feed_u8, false);
    if (f)
        f(v, iq, pairs);
}
void vdl2_feed_s16(vdl2_t *v, const int16_t *iq, size_t pairs) {
    void (*f)(vdl2_t *, const int16_t *, size_t) = MOD_FN("vdl2", vdl2_feed_s16, false);
    if (f)
        f(v, iq, pairs);
}
bool vdl2_in_burst(const vdl2_t *v) {
    bool (*f)(const vdl2_t *) = MOD_FN("vdl2", vdl2_in_burst, false);
    return f && f(v);
}
const vdl2_stats_t *vdl2_stats(const vdl2_t *v) {
    const vdl2_stats_t *(*f)(const vdl2_t *) = MOD_FN("vdl2", vdl2_stats, false);
    return f ? f(v) : NULL;
}
#endif

#ifdef LS_MOD_HAS_TV
/* LAKE TV (board/tv_rx.h): the UI loop's per-frame calls answer "no
   picture" until the app has been opened; `lora tv` loads it. */
int tv_console(int argc, char **argv) {
    int (*f)(int, char **) = MOD_FN("tv", tv_console, true);
    if (f) return f(argc, argv);
    MOD_ABSENT("lora tv");
    return 1;
}
bool tv_service(void) {
    bool (*f)(void) = MOD_FN("tv", tv_service, false);
    return f && f();
}
unsigned tv_menu_ms(void) {
    unsigned (*f)(void) = MOD_FN("tv", tv_menu_ms, false);
    return f ? f() : 0;
}
bool tv_refresh_video(uint32_t poll_us) {
    bool (*f)(uint32_t) = MOD_FN("tv", tv_refresh_video, false);
    return f && f(poll_us);
}
void tv_panel_presented(uint32_t serial, uint32_t service, uint32_t input, uint32_t draw, uint32_t blit) {
    void (*f)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = MOD_FN("tv", tv_panel_presented, false);
    if (f) f(serial, service, input, draw, blit);
}
int tv_wait_ms(int delay) {
    int (*f)(int) = MOD_FN("tv", tv_wait_ms, false);
    return f ? f(delay) : delay;
}
const uint16_t *tv_turned_picture(const uint16_t *src, int turn) {
    const uint16_t *(*f)(const uint16_t *, int) = MOD_FN("tv", tv_turned_picture, false);
    return f ? f(src, turn) : NULL;
}
void tv_bulk_hit(int w, int h) {
    void (*f)(int, int) = MOD_FN("tv", tv_bulk_hit, false);
    if (f) f(w, h);
}
#endif
#ifdef LS_MOD_HAS_W16
#include "w16_tv.h"
#include "w16_spec.h"
#include "w16_lora.h"
/* The W16, a second receiver on the USB port. Plugging one in asks for its
   module; the first question after that sets the device up (it opens nothing
   until then). None of these loads the module itself but the console verb. */
static usb_host_client_handle_t s_w16_client;
static uint8_t s_w16_addr;
bool ls_w16_matches(uint16_t vid, uint16_t pid) { return vid == 0x303A && pid == 0x1001; }
void ls_w16_probe_async(uint8_t addr, usb_host_client_handle_t client)
{
    s_w16_client = client;
    __atomic_store_n(&s_w16_addr, addr, __ATOMIC_RELEASE);
    ls_mod_want("w16");
}
bool ls_w16_note_removed(usb_device_handle_t dev)
{
    bool (*f)(usb_device_handle_t) = MOD_FN("w16", ls_w16_note_removed, false);
    return f && f(dev);
}
bool ls_w16_present(void)
{
    bool (*f)(void) = MOD_FN("w16", ls_w16_present, false);
    if (!f) return false;
    const uint8_t a = __atomic_exchange_n(&s_w16_addr, 0, __ATOMIC_ACQ_REL);
    void (*up)(uint8_t, usb_host_client_handle_t) = a ? MOD_FN("w16", ls_w16_probe_async, false) : NULL;
    if (up) up(a, s_w16_client);
    return f();
}
bool ls_w16_plugged(void) { return __atomic_load_n(&s_w16_addr, __ATOMIC_ACQUIRE) || ls_w16_present(); }
ls_w16_job_t ls_w16_job(void)
{
    ls_w16_job_t (*f)(void) = MOD_FN("w16", ls_w16_job, false);
    return f && ls_w16_present() ? f() : W16_JOB_NONE;
}
w16_spec_state_t ls_w16_spec_ask(uint32_t lo, uint32_t hi)
{
    w16_spec_state_t (*f)(uint32_t, uint32_t) = MOD_FN("w16", ls_w16_spec_ask, false);
    return f ? f(lo, hi) : W16_SPEC_NO_W16;
}
void ls_w16_spec_stop(void)
{
    void (*f)(void) = MOD_FN("w16", ls_w16_spec_stop, false);
    if (f) f();
}
bool ls_w16_spec_read(w16_spec_row_t *out, uint32_t last)
{
    bool (*f)(w16_spec_row_t *, uint32_t) = MOD_FN("w16", ls_w16_spec_read, false);
    return f && f(out, last);
}
const ls_radio_lora_t *ls_w16_lora(void)
{
    const ls_radio_lora_t *(*f)(void) = MOD_FN("w16", ls_w16_lora, false);
    return f && ls_w16_present() ? f() : NULL;
}
static int cmd_w16(int argc, char **argv)
{
    int (*f)(int, char **) = MOD_FN("w16", ls_w16_say, true);
    if (!f) { MOD_ABSENT("w16"); return 1; }
    (void)ls_w16_present();
    return f(argc - 1, argv + 1);
}
void ls_w16_register_console(void)
{
    static const esp_console_cmd_t c = { .command = "w16", .help = "the W16 on USB: w16 hello | status | last", .func = cmd_w16 };
    esp_console_cmd_register(&c);
}
#endif
#include "ls_map_overlay.h"
const ls_weather *ls_wx_bind(void)
{
    const ls_weather *(*get)(void)=MOD_FN("wx",ls_wx_module,false);
    return get ? get() : NULL;
}

#include "ls_mapkit.h"
const ls_mapkit *ls_mapkit_bind(void)
{
    const ls_mapkit *(*get)(void)=MOD_FN("mapkit",ls_mapkit_module,false);
    return get ? get() : NULL;
}

const ls_overlay *ls_geo_bind(void)
{
    const ls_overlay *(*get)(void)=MOD_FN("geo",ls_geo_module,false);
    return get ? get() : NULL;
}

#ifdef LS_MOD_HAS_SPEECH
#include "speech_engine.h"

int speech_engine_init(void) {
    int (*f)(void) = MOD_FN("speech", speech_engine_init, true);
    return f ? f() : SPEECH_ENGINE_NO_MEMORY;
}
int speech_engine_say(speech_voice_t voice, const char *text, uint8_t *arena,
                      size_t size, speech_sink_fn sink, void *ctx, speech_engine_stats_t *stats) {
    int (*f)(speech_voice_t, const char *, uint8_t *, size_t, speech_sink_fn, void *, speech_engine_stats_t *) =
        MOD_FN("speech", speech_engine_say, false);
    if (f) return f(voice, text, arena, size, sink, ctx, stats);
    if (stats) *stats = (speech_engine_stats_t){0};
    return SPEECH_ENGINE_NO_MEMORY;
}
void speech_engine_clear_words(bool on) {
    void (*f)(bool) = MOD_FN("speech", speech_engine_clear_words, false);
    if (f) f(on);
}
void speech_engine_reader(bool (*fn)(const char *, char *, unsigned)) {
    void (*f)(bool (*)(const char *, char *, unsigned)) = MOD_FN("speech", speech_engine_reader, false);
    if (f) f(fn);
}
bool speech_engine_rules(const char *word, char *ipa, unsigned cap) {
    bool (*f)(const char *, char *, unsigned) = MOD_FN("speech", speech_engine_rules, true);
    return f && f(word, ipa, cap);
}
#endif

#ifdef LS_MOD_HAS_VOICE
#include "voice_player.h"
#include "ls_voice_tray.h"
bool ls_voice_tray(voice_tray_t *v, tui_surface *sf, tui_rect a, ls_tk_t key, char ch, int x, int y)
{
    bool (*f)(voice_tray_t *, tui_surface *, tui_rect, ls_tk_t, char, int, int) =
        MOD_FN("voice", ls_voice_tray, true);
    return f && f(v, sf, a, key, ch, x, y);
}
/* Called by the speech task, whose stack is in PSRAM: it may not load a module
   from flash itself. It asks for it, the built-in voice speaks meanwhile. */
voice_say_t voice_player_say(const char *id, const char *text, voice_sink_fn sink, void *ctx, uint32_t *samples)
{
    ls_mod_used("voice");               /* first, so that it cannot leave between here and the call */
    voice_say_t (*f)(const char *, const char *, voice_sink_fn, void *, uint32_t *) = MOD_FN("voice", voice_player_say, false);
    *samples = 0;
    if (!f) { ls_mod_want("voice"); return VOICE_SAY_NO; }
    return f(id, text, sink, ctx, samples);
}
void voice_player_rest(void)
{
    void (*f)(void) = MOD_FN("voice", voice_player_rest, false);
    if (f) f();
}
bool voice_player_ready(void)
{
    if (ls_mod_loaded("voice")) return true;
    ls_mod_want("voice");
    return false;
}
#endif

#ifdef LS_MOD_HAS_WORDS
#include "audio/words/word_reader.h"
#include "audio/speech_text.h"
/* Called by the speech task, whose stack is in PSRAM: it may not load a module
   from flash itself. It asks for it; the voice's own rules read meanwhile. */
void word_reader_want(void) { ls_mod_want("words"); }
bool word_reader_ready(void)
{
    ls_mod_used("words");
    if (ls_mod_loaded("words")) return true;
    word_reader_want();
    return false;
}
bool speech_text_next(const char **text, char *out, size_t n)
{
    ls_mod_used("words");
    bool (*f)(const char **, char *, size_t) = MOD_FN("words", speech_text_next, false);
    if (!f) { word_reader_want(); return false; }
    return f(text, out, n);
}
bool word_reader_bind(const void *list, uint32_t bytes, const void *net, uint32_t len)
{
    ls_mod_used("words");
    bool (*f)(const void *, uint32_t, const void *, uint32_t) = MOD_FN("words", word_reader_bind, false);
    if (!f) { word_reader_want(); return false; }
    return f(list, bytes, net, len);
}
bool word_reader_word(const char *word, char *ipa, unsigned cap)
{
    ls_mod_used("words");               /* first, so that it cannot leave between here and the call */
    bool (*f)(const char *, char *, unsigned) = MOD_FN("words", word_reader_word, false);
    if (!f) { word_reader_want(); return false; }
    return f(word, ipa, cap);
}
bool word_reader_ids(const char **text, uint8_t *ids, int max, int *n)
{
    ls_mod_used("words");
    bool (*f)(const char **, uint8_t *, int, int *) = MOD_FN("words", word_reader_ids, false);
    if (!f) { word_reader_want(); return false; }
    return f(text, ids, max, n);
}
void word_reader_rest(void)
{
    void (*f)(void) = MOD_FN("words", word_reader_rest, false);
    if (f) f();
}
#endif

/* The first line from a 1W with LEARN brings its module in; it stays while it
   has something to do. */
#ifdef LS_MOD_HAS_LEARN
#include "learn/ln_run.h"
#include "ls_node_lines.h"
bool ls_learn_poll(ls_notice_t *out) {
    bool (*f)(ls_notice_t *) = MOD_FN("learn", ls_learn_poll, false);
    if (f) return f(out);
    if (ls_node_lines_waiting()) ls_mod_want("learn");
    return false;
}
#endif

#ifdef LS_MOD_HAS_FALLS
#include "ls_tune_to.h"
int ls_tune_to_list(uint32_t hz, ls_rsel_radio_t heard, const char *last, ls_tune_to_t *out, int max) {
    int (*f)(uint32_t, ls_rsel_radio_t, const char *, ls_tune_to_t *, int) = MOD_FN("falls", ls_tune_to_list, true);
    return f ? f(hz, heard, last, out, max) : 0;
}
bool ls_tune_to_run(const ls_tune_to_t *t, uint32_t hz, ls_rsel_radio_t heard, char *msg, int n) {
    bool (*f)(const ls_tune_to_t *, uint32_t, ls_rsel_radio_t, char *, int) = MOD_FN("falls", ls_tune_to_run, true);
    return f && f(t, hz, heard, msg, n);
}
void ls_tune_to_open(uint32_t hz, ls_rsel_radio_t heard, const char *name, void (*here)(uint32_t), void (*said)(const char *)) {
    void (*f)(uint32_t, ls_rsel_radio_t, const char *, void (*)(uint32_t), void (*)(const char *)) = MOD_FN("falls", ls_tune_to_open, true);
    if (f) f(hz, heard, name, here, said);
}
#endif

#ifdef LS_MOD_HAS_FSKBENCH
/* A receive listens for up to two minutes: held, not only used. */
static int fskbench(const char *name, int argc, char **argv) {
    int (*f)(int, char **) = ls_mod_hold_sym("fskbench", name, true);
    if (!f) {
        MOD_ABSENT("lora");
        return 1;
    }
    const int rc = f(argc, argv);
    ls_mod_drop("fskbench");
    return rc;
}
int sx1262_receive_command(int argc, char **argv);
int sx1262_receive_command(int argc, char **argv) { return fskbench("sx1262_receive_command", argc, argv); }
int sx1262_transmit_command(int argc, char **argv);
int sx1262_transmit_command(int argc, char **argv) { return fskbench("sx1262_transmit_command", argc, argv); }
int sx1262_capture_command(int argc, char **argv);
int sx1262_capture_command(int argc, char **argv) { return fskbench("sx1262_capture_command", argc, argv); }
#endif

#ifdef LS_MOD_HAS_LAPKIT
#include "../../../app-sdk/include/lakeshark_ui.h"
#include "ls_lap_kit.h"
#include "ls_lap_map.h"
#include "ls_lap_net_audio.h"
#include "ls_lap_system.h"
#include "ls_lap_usage.h"
/* A store app that is entered is told to the module, so that brings it in. The
   rest is about what the module shows or fetches: without it that is nothing. */
#define KIT(sym) MOD_FN("lapkit", sym, false)
void ls_lap_kit_begin(void) {
    void (*f)(void) = MOD_FN("lapkit", ls_lap_kit_begin, true);
    if (f) f();
}
void ls_lap_kit_end(void) {
    void (*f)(void) = KIT(ls_lap_kit_end);
    if (f) f();
}
int ls_lap_kit_desk_key(int col, int row) {
    int (*f)(int, int) = KIT(ls_lap_kit_desk_key);
    return f ? f(col, row) : -1;
}
bool ls_lap_dialog_active(void) {
    bool (*f)(void) = KIT(ls_lap_dialog_active);
    return f && f();
}
void ls_lap_dialog_forget(void) {
    void (*f)(void) = KIT(ls_lap_dialog_forget);
    if (f) f();
}
bool lap_ui_overlay(void) {
    bool (*f)(void) = KIT(lap_ui_overlay);
    return f ? f() : ls_lap_api_inside() && ls_lap_system_picker_active();
}
/* Without the module there is nobody to ask: the answer is no. */
int ls_lap_dialog_serve(int port) {
    int (*f)(int) = KIT(ls_lap_dialog_serve);
    return f ? f(port) : LAP_RX_EUNSUPPORTED;
}
int lap_dialog_poll(int id, char *out, size_t cap, int *value) {
    int (*f)(int, char *, size_t, int *) = KIT(lap_dialog_poll);
    return f ? f(id, out, cap, value) : LAP_RX_EINVAL;
}
void lap_dialog_cancel(int id) {
    void (*f)(int) = KIT(lap_dialog_cancel);
    if (f) f(id);
}
int ls_lap_dmr_prompt(const char *text, const char *target);
int ls_lap_dmr_prompt(const char *text, const char *target) {
    int (*f)(const char *, const char *) = KIT(ls_lap_dmr_prompt);
    return f ? f(text, target) : LAP_RX_EACCES;
}
int ls_lap_nfm_consent(uint32_t hz, int tone, int dialog);
int ls_lap_nfm_consent(uint32_t hz, int tone, int dialog) {
    int (*f)(uint32_t, int, int) = KIT(ls_lap_nfm_consent);
    return f ? f(hz, tone, dialog) : LAP_RX_EACCES;
}
void ls_lap_map_end(void) {
    void (*f)(void) = KIT(ls_lap_map_end);
    if (f) f();
}
void ls_lap_mixrf_end(void);
void ls_lap_mixrf_end(void) {
    void (*f)(void) = KIT(ls_lap_mixrf_end);
    if (f) f();
}
bool ls_lap_wifi_http_service(void) {
    bool (*f)(void) = KIT(ls_lap_wifi_http_service);
    return f && f();
}
bool ls_lap_netdiag_service(void) {
    bool (*f)(void) = KIT(ls_lap_netdiag_service);
    return f && f();
}
bool ls_lap_udp_service(void) {
    bool (*f)(void) = KIT(ls_lap_udp_service);
    return f && f();
}
ls_lap_usage_t ls_lap_http_usage(unsigned slot) {
    ls_lap_usage_t (*f)(unsigned) = KIT(ls_lap_http_usage);
    return f ? f(slot) : (ls_lap_usage_t){0};
}
ls_lap_usage_t ls_lap_netdiag_usage(unsigned slot) {
    ls_lap_usage_t (*f)(unsigned) = KIT(ls_lap_netdiag_usage);
    return f ? f(slot) : (ls_lap_usage_t){0};
}
ls_lap_usage_t ls_lap_udp_usage(unsigned slot) {
    ls_lap_usage_t (*f)(unsigned) = KIT(ls_lap_udp_usage);
    return f ? f(slot) : (ls_lap_usage_t){0};
}
#undef KIT
#endif

#ifdef LS_MOD_HAS_STATIONS
#include "screens/main/fm_stations.h"
bool fm_stations_draw(tui_surface *sf, tui_rect a) {
    bool (*f)(tui_surface *, tui_rect) = MOD_FN("stations", fm_stations_draw, true);
    return f && f(sf, a);
}
bool fm_stations_input(bool touch, int x, int y) {
    bool (*f)(bool, int, int) = MOD_FN("stations", fm_stations_input, false);
    return f && f(touch, x, y);
}
#endif

#ifdef LS_MOD_HAS_FM
void ls_scr_fm_show_page(int page) {
    void (*f)(int) = MOD_FN("fm", ls_scr_fm_show_page, true);
    if (f) f(page);
}
#endif

#endif
