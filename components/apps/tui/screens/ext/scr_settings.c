/* Settings: a first page of what changes often, and menus for the rest. */

#include "scr_sq_kit.h"
#include "../../ls_tui_screen.h"
#include "esp_attr.h"

#include <stdio.h>
#include <string.h>

#include "../../ls_theme.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_box.h"
#include "../../ls_icons.h"
#include "core/settings.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "ls_keypad.h"
#include "ls_lora_port.h"
#include "board/ls_lora.h"
#if LS_TV_RX_USB
#include "w16_tv.h"
#endif
/* Brightness and auto-dim go through display_ctl, which applies as
   well as stores. */
#include "core/display_ctl.h"
#include "../../ls_notify.h"
#include "board/ls_haptic.h"
/* Whether speech exists, so the spoken greeting and voice are offered only then. */
#include "audio/speech.h"
#include "audio/tone.h"
#include "audio/audio_out.h"
#include "audio/audio_events.h"
#include "../../ls_voice_opts.h"
#include "../../ls_key_face.h"
#include "../../ls_picker.h"
#include "../../ls_app.h"
#include "../../ls_value.h"
#include "../../ls_i18n.h"
#include "../../ls_action.h"
#include "../../ls_quick.h"
#include "../../ls_lap_service.h"
#include "../../ls_power.h"
#include "ls_gauge.h"
#include "core/ls_tz.h"
#include "../../ls_braille.h"
#include "../../ls_tui_touch.h"
#include "../../ls_slider_drag.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_keyboard.h"
#include "../../ls_calls.h"
#include "../../ls_radios_stop.h"
#include "radio_endpoint.h"
#include "../../ls_radio_panel.h"
#include "../../ls_level.h"
#include "../../ls_lock.h"
#include "../../ls_saver.h"
#include "../../ls_slide_ui.h"
#include "../../ls_netui.h"
#include "ls_hub.h"

static int s_sel;

typedef struct {
    const char *label;
    void (*show)(char *buf, size_t len);
    void (*next)(void);
    /* A level: drawn with < and >, which a tap or LEFT/RIGHT step through
       without wrapping. NULL for a setting that cycles. */
    void (*step)(int dir);
    /* How the value is drawn. A switch says whether it is on (a green pill,
       or a red one when `warn`: on is the state to notice); a level says
       where it sits, 0..100, for its meter. */
    int  (*on)(void);
    int  (*pct)(void);
    /* A level set outright, 0..100: what a finger on its slider does. */
    void (*set)(int pct);
    /* The same while a finger is still dragging the slider: live, not saved;
       `set` saves the level the finger lets go at. */
    void (*preview)(int pct);
    /* A row with nothing to show right now (a service slot not in use). */
    bool (*hidden)(void);
    bool warn;
    /* The row opens somewhere else: drawn with an arrow. */
    bool go;
    /* A choice drawn whole, every answer a key of its own. OPT_AT: the one in
       force; OPT_NAME: *name for answer i, false past the last; OPT_PICK. */
    int  (*opt)(int op, int i, const char **name);
    /* Short enough to share a line with its neighbour. */
    bool half;
} item_t;
enum { OPT_AT, OPT_NAME, OPT_PICK };

/* ---- brightness --------------------------------------------------------
   Through display_ctl. These rows wrote the stored value alone, and
   display_ctl reads the store once at boot, so a brightness change made here
   reached the panel on the next power-up and auto-dim never heard of any of
   them. */
static void bri_show(char *b, size_t n) { snprintf(b, n, "%d %%", display_ctl_get_user()); }
static void bri_next(void)
{
    int v = display_ctl_get_user() + 20;

    if (v > 100) v = 5;
    display_ctl_set_user(v);
}
/* A level too: < and > step by ten and stop at 5 and 100, so the panel is
   never stepped dark. */
static void bri_step(int dir)
{
    const int v = display_ctl_get_user() + dir * 10;
    display_ctl_set_user(v < 5 ? 5 : v > 100 ? 100 : v);
}

/* A choice from a table of words, as the option call asks for it. */
#define PICK_FN(fn, words, n, at, pick) \
    static int fn(int op, int i, const char **name) \
    { \
        if (op == OPT_AT) return at; \
        if (i < 0 || i >= (int)(n)) return false; \
        if (op == OPT_NAME) { *name = words; return true; } \
        pick; \
        return true; \
    }

/* ---- auto dim ---------------------------------------------------------- */
static void dim_show(char *b, size_t n) { snprintf(b, n, "%s", display_ctl_autodim_enabled() ? ls_tr("on") : ls_tr("off")); }
static void dim_next(void) { display_ctl_set_autodim(!display_ctl_autodim_enabled()); }

static const int DIM_S[] = { 15, 30, 60, 120, 240 };
static void dimt_show(char *b, size_t n) { snprintf(b, n, ls_tr("%d s"), display_ctl_autodim_timeout()); }
static void dimt_step(int dir)
{
    const int cur = display_ctl_autodim_timeout();
    if (dir > 0) {
        for (int i = 0; i < 5; i++)
            if (DIM_S[i] > cur) { display_ctl_set_autodim_timeout(DIM_S[i]); return; }
    } else {
        for (int i = 4; i >= 0; i--)
            if (DIM_S[i] < cur) { display_ctl_set_autodim_timeout(DIM_S[i]); return; }
    }
}
static const char *const DIM_W[] = { "15 s", "30 s", "1 min", "2 min", "4 min" };
static int dimt_at(void)
{
    int i = 0;
    while (i < 4 && DIM_S[i] < display_ctl_autodim_timeout()) i++;
    return i;
}
static void dimt_next(void) { dimt_step(+1); }
PICK_FN(dimt_opt, DIM_W[i], 5, dimt_at(), display_ctl_set_autodim_timeout(DIM_S[i]))

/* ---- volume ------------------------------------------------------------ */
/* The live volume, not the stored one: this used to write only the saved
   setting, so the box changed and the speaker (spoken callouts included) did
   not until the next boot. audio_volume_set() moves the codec and saves. */
static void vol_show(char *b, size_t n) { snprintf(b, n, "%d %%", audio_volume_get()); }
static void vol_step(int dir)
{
    const int v = audio_volume_get() + dir * 5;
    audio_volume_set(v < 0 ? 0 : v > 100 ? 100 : v);
}
static void vol_next(void) { vol_step(+1); }

static void mute_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(audio_is_muted() ? "MUTED" : "sound on")); }
static void mute_next(void) { audio_toggle_mute(); }

static void theme_show(char *b, size_t n)
{
    const ls_tui_theme_t *t = ls_tui_get_theme();
    const char *name = t && t->name ? t->name : "?";
    if (ls_tui_daylight()) snprintf(b, n, ls_tr("%s, after Daylight"), name);
    else                   snprintf(b, n, "%s", name);
}
static void theme_next(void)
{
    const ls_tui_theme_t *nx = ls_tui_theme_next(ls_tui_get_theme());
    if (!nx) return;
    ls_tui_set_theme(nx);
    settings_set_theme(ls_tui_theme_index(nx));
}

static int theme_opt(int op, int i, const char **name)
{
    if (op == OPT_AT) return ls_tui_theme_index(ls_tui_get_theme());
    const ls_tui_theme_t *t = i < ls_tui_theme_count() ? ls_tui_theme_at(i) : NULL;
    if (!t) return false;
    if (op == OPT_NAME) { *name = t->name; return true; }
    ls_tui_set_theme(t);
    settings_set_theme(i);
    return true;
}
/* ---- daylight ----------------------------------------------------------
   "These amoleds are kinda dim in sunlight, will need a toggle for
   a daylight high contrast mode" - "So white theme, not black". Live and
   stored, like the theme, and it never forgets which theme it is covering.
   See ls_theme.h for why it is a toggle and not a theme. */
static void day_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tui_daylight() ? ls_tr("on") : ls_tr("off")); }
static void day_next(void)
{
    const bool on = !ls_tui_daylight();
    ls_tui_set_daylight(on);
    settings_set_daylight(on);
}

/* ---- misc booleans ----------------------------------------------------- */
static void usb_show(char *b, size_t n) { snprintf(b, n, "%s", app_usb_autoreboot() ? ls_tr("on") : ls_tr("off")); }
static void usb_next(void) { app_set_usb_autoreboot(!app_usb_autoreboot()); }
static void keylight_show(char *b,size_t n) { snprintf(b,n,"%s",ls_tr(settings_get_keyboard_light()?"on":"off")); }
static void keylight_next(void)
{
    const bool on=!settings_get_keyboard_light();
    if(ls_keypad_backlight(on)==ESP_OK) settings_set_keyboard_light(on);
}

/* The words have to be the firmware's words. */

static const char *boot_word(int i) { static const char *const M[] = { "off", "chirp", "spoken" }; return M[i]; }
static int boot_at(void) { const int m = settings_get_boot_sound(); return m == 2 && !speech_available() ? 1 : m; }
static void boot_show(char *b, size_t n)
{
    const int m = boot_at();
    snprintf(b, n, "%s", (m >= 0 && m < 3) ? ls_tr(boot_word(m)) : "?");
}
PICK_FN(boot_opt, boot_word(i), speech_available() ? 3 : 2, boot_at(), settings_set_boot_sound(i))
static void boot_next(void)
{
    const int modes = speech_available() ? 3 : 2;
    int m = settings_get_boot_sound();
    if (m == 2 && !speech_available()) m = 1;
    settings_set_boot_sound((m + 1) % modes);
}

static void keydim_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(display_ctl_keyboard_dim() ? "with screen" : "off")); }
static void keydim_next(void) { display_ctl_set_keyboard_dim(!display_ctl_keyboard_dim()); }

/* ---- voice -------------------------------------------------------------- */

/* The voice, its level, a test, and what each app says aloud. */

static void voice_show(char *b, size_t n)
{
    char used[SPEECH_VOICE_NAME_MAX];
    speech_voice_used(used, sizeof(used));
    if (speech_available())
        snprintf(b, n, "%s %d%%", used, speech_volume_get());
    else
        snprintf(b, n, "%s", ls_tr("off"));
}
static void voice_next(void)
{
    ls_voice_settings();
}

/* ---- font --------------------------------------------------------------- */

static void font_show(char *b, size_t n)
{
    snprintf(b, n, "%s", ls_tui_font_label(ls_tui_font_index()));
}
static void font_next(void)
{
    int next = (ls_tui_font_index() + 1) % ls_tui_font_count();
    /* the slide sheets need 40 columns: the 15x26 face leaves a square 32 */
    if (ls_tui_is_square() && !strcmp(ls_tui_font_label(next), "15x26")) next = (next + 1) % ls_tui_font_count();
    ls_tui_set_font_index(next);
    ls_tui_screen_request_regrid();
}

static void font_pick(int i) { ls_tui_set_font_index(i); ls_tui_screen_request_regrid(); }
PICK_FN(font_opt, ls_tui_font_label(i), ls_tui_font_count(), ls_tui_font_index(), font_pick(i))

/* ---- alerts ------------------------------------------------------------- */

static void ring_show(char *b, size_t n) { snprintf(b, n, "%s", settings_get_alert_ring() ? ls_tr("on") : ls_tr("off")); }
static void ring_next(void)
{
    const bool en = !settings_get_alert_ring();
    settings_set_alert_ring(en);
    ls_notify_set_alerts(settings_get_alert_ring(), ls_notify_vibe());
}
/* Which sound a notification makes. Tapping cycles it and plays the new one,
   so the choice is heard rather than read. */
static void nsound_show(char *b, size_t n)
{
    int count = 0, cur = 0;
    const char *const *names = settings_notification_sound_names(&count, &cur);
    if (!names || cur < 0 || cur >= count) { snprintf(b, n, "?"); return; }
    size_t i = 0;
    for (; names[cur][i] && i + 1 < n; i++)
        b[i] = (char)(names[cur][i] >= 'A' && names[cur][i] <= 'Z' ? names[cur][i] + 32 : names[cur][i]);
    b[i] = 0;
}
static void nsound_next(void)
{
    settings_cycle_notification_sound();
    (void)snd_alert_start();
}
static int nsound_opt(int op, int i, const char **name)
{
    int n = 0, at = 0;
    const char *const *w = settings_notification_sound_names(&n, &at);
    if (op == OPT_AT) return at;
    if (!w || i < 0 || i >= n) return false;
    if (op == OPT_NAME) { *name = w[i]; return true; }
    /* one step at a time: the store's own way round, heard once at the end */
    for (int k = 0; k < n && at != i; k++) { settings_cycle_notification_sound(); (void)settings_notification_sound_names(NULL, &at); }
    (void)snd_alert_start();
    return true;
}
/* Vibrate is the board's one vibration switch: taps, alerts and detections.
   It used to set alert vibration only, so the console's 'haptic off' left
   this row saying "on" while nothing buzzed, and nothing here could turn it
   back. Off stops the motor at once; on gives one buzz, so the choice is felt. */
static bool vibe_now(void) { return ls_haptic_enabled() && settings_get_alert_vibe(); }
static void vibe_show(char *b, size_t n) { snprintf(b, n, "%s", vibe_now() ? ls_tr("on") : ls_tr("off")); }
static void vibe_next(void)
{
    const bool en = !vibe_now();
    settings_set_alert_vibe(en);
    /* A refused write leaves the row, the motor and the notifier as they were. */
    if (settings_get_alert_vibe() != en) return;
    if (!en) ls_haptic_stop();
    ls_haptic_set_enabled(en);
    settings_set_haptics(en);
    ls_notify_set_alerts(ls_notify_ring(), en);
    if (en) (void)ls_haptic_play(LS_HAPTIC_CONFIRM);
}

/* ---- update ------------------------------------------------------------- */

/* Updates over WiFi live in main and have an app of their own, UPDATE in
   SYSTEM. This row shows where they stand and opens that app. */
static void update_show(char *b, size_t n)
{
    ls_val_t v;
    if (ls_value_read("ota.state", &v, NULL) && v.kind == LS_VAL_TEXT && v.s)
        snprintf(b, n, "%s", ls_tr(v.s));
    else
        snprintf(b, n, "%s", ls_tr("not in this build"));
}
/* ENTER opens UPDATE, which checks as it opens. */
static void update_next(void) { (void)ls_app_open_id("update"); }

/* Daily or Off. Off means the board never looks for an update by itself,
   not even a quiet one; the UPDATE app's CHECK still works. */
static void updchk_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(settings_get_update_check() ? "Daily" : "Off")); }
static void updchk_next(void) { settings_set_update_check(!settings_get_update_check()); }

/* Where the LoRa radio is wired: the board's socket or a module on the
   header. With nothing else saved the header is the board's CON1 module;
   'lora port' sets other pins. A change waits for a reboot, and the header
   takes the keyboard's pins when its wiring needs them. */
static void loraport_show(char *b, size_t n)
{
    ls_lora_port_t next;
    ls_lora_port_saved(&next);
    const ls_lora_port_t *now = ls_lora_port();
    const char *what = ls_tr(!next.header ? "onboard"
                     : ls_lora_port_is_con1(&next) ? "header CON1"
                     : ls_lora_port_on_socket(&next) ? "header, socket pins" : "header, own pins");
    /* the whole saved port against what this boot runs: a changed table or
       TCXO waits for a reboot just as a changed pin does */
    ls_lora_port_t shown = next;
    if (!shown.header) ls_lora_port_board(&shown);
    if (!ls_lora_port_same(&shown, now)) snprintf(b, n, ls_tr("%s, reboot to apply"), what);
    else snprintf(b, n, "%s%s", what, ls_lora_port_blocks_keyboard() ? ls_tr(", keyboard off") : "");
}
static void loraport_next(void)
{
    /* the row shows the result: a refused save leaves it as it was */
    char why[96];
    (void)ls_lora_port_toggle(why, sizeof(why));
}

/* Which T-LR2021 the header module is: the V0.3 and V1.0 switch table or the
   older V0.2 one. Custom pins from 'lora port' are shown and never changed
   from here. */
static void loramod_show(char *b, size_t n)
{
    ls_lora_port_t next;
    ls_lora_port_saved(&next);
    const char *what = ls_lora_port_on_socket(&next) || ls_lora_port_is_v03(&next) ? "V0.3 / V1.0"
                     : ls_lora_port_is_v02(&next) ? "V0.2" : ls_tr("custom (lora port)");
    /* only a header port is running a table; onboard keeps it for later */
    ls_lora_port_t shown = next;
    if (!shown.header) ls_lora_port_board(&shown);
    if (!ls_lora_port_same(&shown, ls_lora_port())) snprintf(b, n, ls_tr("%s, reboot to apply"), what);
    else snprintf(b, n, "%s", what);
}
static void loramod_next(void)
{
    char why[96];
    (void)ls_lora_port_next_module(why, sizeof(why));
}

/* The file hotspot: its name and this board's own password (made once and
   kept; see ls_wifi_ap_pass.h). One tap arms, a second makes a new password -
   a phone already joined has to join again, so it is never one stray tap. */
static bool s_ap_armed;
static void ap_show(char *b, size_t n)
{
    ls_val_t ssid, pass;
    if (!ls_value_read("wifi.ap_pass", &pass, NULL) || pass.kind != LS_VAL_TEXT || !pass.s) {
        snprintf(b, n, "%s", ls_tr("not in this build"));
        return;
    }
    if (s_ap_armed) { snprintf(b, n, "%s", ls_tr("tap again for a new password")); return; }
    const bool named = ls_value_read("wifi.ap_ssid", &ssid, NULL) && ssid.kind == LS_VAL_TEXT && ssid.s;
    snprintf(b, n, "%s  %s", named ? ssid.s : "", pass.s);
}
static void ap_next(void)
{
    if (!s_ap_armed) { s_ap_armed = true; return; }
    s_ap_armed = false;
    ls_val_t out;
    (void)ls_action_call("wifi.ap_renew", NULL, &out, ls_quick_grant_builtin());
}

static void lock_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr("lock now")); }
static void lock_next(void) { ls_tui_set_locked(true); }
static bool no_pin(void) { return !ls_lock_has_pin(); }
static void rmpin_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr("asks for the PIN")); }

/* Holds the screen the way it is now: the board stops turning it to match
   how it is held. Attaching the keyboard still turns it. */
static void rotlock_show(char *b, size_t n) { snprintf(b, n, "%s", settings_get_auto_rotate() ? ls_tr("off") : ls_tr("on")); }
static void rotlock_next(void) { settings_set_auto_rotate(!settings_get_auto_rotate()); }

/* English or Ukrainian. The change is live: the next frame is drawn in it,
   and ls_i18n hands it to the setting (installed at boot). */
static void lang_show(char *b, size_t n) { snprintf(b, n, "%s", ls_i18n_lang_name(ls_i18n_lang())); }
PICK_FN(lang_opt, ls_i18n_lang_name((ls_lang_t)i), 2, ls_i18n_lang(), ls_i18n_set_lang((ls_lang_t)i))
static void lang_next(void) { ls_i18n_set_lang(ls_i18n_next(ls_i18n_lang())); }

/* ---- how each value reads ---------------------------------------------- */

static int vol_pct(void)      { return audio_volume_get(); }
static int bri_pct(void)      { return display_ctl_get_user(); }
/* Both levels move in fives, the steps their keys take. */
static int vol_level(int v) { v = (v + 2) / 5 * 5; return v < 0 ? 0 : v > 100 ? 100 : v; }
static int bri_level(int v) { v = (v + 2) / 5 * 5; return v < 5 ? 5 : v > 100 ? 100 : v; }
/* A level a drag has put on the speaker or the panel without saving it. */
static bool s_vol_unsaved, s_bri_unsaved;
/* Only on a change, since both save - or to save what a drag left live,
   which is the level already showing. */
static void vol_set(int v)
{
    v = vol_level(v);
    if (v != audio_volume_get() || s_vol_unsaved) audio_volume_set(v);
    s_vol_unsaved = false;
}
static void bri_set(int v)
{
    v = bri_level(v);
    if (v != display_ctl_get_user() || s_bri_unsaved) display_ctl_set_user(v);
    s_bri_unsaved = false;
}
static void vol_preview(int v)
{
    v = vol_level(v);
    if (v == audio_volume_get()) return;
    audio_volume_preview(v);
    s_vol_unsaved = true;
}
static void bri_preview(int v)
{
    v = bri_level(v);
    if (v == display_ctl_get_user()) return;
    display_ctl_preview_user(v);
    s_bri_unsaved = true;
}
static int mute_on(void)      { return audio_is_muted(); }
static int rotlock_on(void)   { return !settings_get_auto_rotate(); }
static int day_on(void)       { return ls_tui_daylight(); }
static int dim_on(void)       { return display_ctl_autodim_enabled(); }
static int dimt_pct(void)     { return display_ctl_autodim_timeout() * 100 / 240; }
static int ring_on(void)      { return settings_get_alert_ring(); }
static int vibe_on(void)      { return vibe_now(); }
static int keylight_on(void)  { return settings_get_keyboard_light(); }
static int keydim_on(void)    { return display_ctl_keyboard_dim(); }
static int usb_on(void)       { return app_usb_autoreboot(); }
static int updchk_on(void)    { return settings_get_update_check(); }

/* ---- power ---------------------------------------------------------------
   The mode and what WATCH keeps: choices stepped with < and > as well as a
   tap, so the one wanted is reached without going round. */
static void pmode_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(ls_power_mode_name(ls_power_mode()))); }
static void pmode_step(int dir)
{
    const int m = ((int)ls_power_mode() + (dir < 0 ? LS_PWR_MODES - 1 : 1)) % LS_PWR_MODES;
    ls_power_set_mode((ls_pwr_mode_t)m);
}
static void pmode_next(void) { pmode_step(+1); }
PICK_FN(pmode_opt, ls_power_mode_name(i), LS_PWR_MODES, ls_power_mode(), ls_power_set_mode((ls_pwr_mode_t)i))
static void pkeep_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(ls_power_keep_name(ls_power_keep()))); }
static void pkeep_step(int dir)
{
    const int k = ((int)ls_power_keep() + (dir < 0 ? LS_KEEPS - 1 : 1)) % LS_KEEPS;
    ls_power_set_keep((ls_pwr_keep_t)k);
}
static void pkeep_next(void) { pkeep_step(+1); }
PICK_FN(pkeep_opt, ls_power_keep_name(i), LS_KEEPS, ls_power_keep(), ls_power_set_keep((ls_pwr_keep_t)i))

/* Native apps' background services: one row each, there only while one runs. */
static ls_lap_service_info_t service_rows[4];
static int s_service_n;
static int services_refresh(void)
{
    const int n = ls_lap_services(service_rows, 4);
    for (int i = n; i < 4; i++) memset(&service_rows[i], 0, sizeof(service_rows[i]));
    s_service_n = n;
    return n;
}
static void service_show(unsigned i, char *b, size_t n)
{
    if (i >= (unsigned)s_service_n) snprintf(b, n, "%s", ls_tr("none"));
    else snprintf(b, n, "STOP %.15s (%lu us)", service_rows[i].name, (unsigned long)service_rows[i].stats.last_us);
}
static void service_stop(unsigned i)
{
    /* Stop exactly the row last presented, even if another resident ends. */
    if (i < 4 && service_rows[i].id[0]) ls_lap_service_request_stop(service_rows[i].id);
}
#define SERVICE_ROW(i) static void svc_show_##i(char *b, size_t n) { service_show(i, b, n); } \
    static void svc_stop_##i(void) { service_stop(i); } \
    static bool svc_hide_##i(void) { return i >= s_service_n; }
SERVICE_ROW(0) SERVICE_ROW(1) SERVICE_ROW(2) SERVICE_ROW(3)
#undef SERVICE_ROW

/* ---- scroll: what a finger may pull (ls_slide_ui.h) ------------------------ */
#if LS_HAS_SLIDES
#define SWIPE_ROW(name, field, yes, no) \
    static int  name##_on(void) { return !ls_slide_opts().field; } \
    static void name##_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(name##_on() ? yes : no)); } \
    static void name##_next(void) { ls_slide_opts_t o = ls_slide_opts(); o.field = !o.field; ls_slide_opts_set(o); }
SWIPE_ROW(swpage, no_pages, "on", "off")
SWIPE_ROW(swdrop, no_drop, "on", "off")
SWIPE_ROW(swkeys, hide_keys, "shown", "hidden")
SWIPE_ROW(swback, no_back, "on", "off")
#undef SWIPE_ROW
static int  swtabs_on(void) { return ls_slide_opts().show_tabs; }
static void swtabs_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(swtabs_on() ? "shown" : "hidden")); }
static void swtabs_next(void) { ls_slide_opts_t o = ls_slide_opts(); o.show_tabs = !o.show_tabs; ls_slide_opts_set(o); }
/* In the order of the pull: short, normal, long; stored 1, 0, 2. */
static const uint8_t REACH[] = { 1, 0, 2 };
static const char *const REACH_W[] = { "short", "normal", "long" }, *const PACE_W[] = { "quick", "soft", "at once" };
static int  swreach_at(void) { const int r = ls_slide_opts().reach % 3; return r == 2 ? 2 : !r; }
static void swreach_pick(int i) { ls_slide_opts_t o = ls_slide_opts(); o.reach = REACH[i]; ls_slide_opts_set(o); }
static int  swpace_at(void) { return ls_slide_opts().pace % 3; }
static void swpace_pick(int i) { ls_slide_opts_t o = ls_slide_opts(); o.pace = (uint8_t)i; ls_slide_opts_set(o); }
PICK_FN(swreach_opt, REACH_W[i], 3, swreach_at(), swreach_pick(i))
PICK_FN(swpace_opt, PACE_W[i], 3, swpace_at(), swpace_pick(i))
static void swreach_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(REACH_W[swreach_at()])); }
static void swpace_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(PACE_W[swpace_at()])); }
static void swreach_next(void) { swreach_pick((swreach_at() + 1) % 3); }
static void swpace_next(void) { swpace_pick((swpace_at() + 1) % 3); }
#if defined(LS_SWIPE_TRIAL)
#define sw_fixed NULL
#else
static bool sw_fixed(void) { return true; }      /* a square screen has its keys on the sheets for good */
#endif
/* Tabs hide on the drop-down only while there is one. */
#if defined(LS_SWIPE_TRIAL)
static bool swtabs_away(void) { return ls_slide_opts().no_drop; }
#else
static bool swtabs_away(void) { return true; }
#endif
#endif

/* ---- pages ---------------------------------------------------------------
   Two levels and no more: the first page has the controls reached for most
   (volume, brightness, mute, lock, rotate) over six cards, each in its own
   colour, and a card opens its page. A page lists its settings under a live
   panel of what they act on; BACK, ESC or BACKSPACE return. */

#define HUE_HI(h) ((uint8_t)((h) | TUI_BRIGHT))
enum { SETP_FIND = -1, SETP_ROOT, SETP_DISPLAY, SETP_SOUND, SETP_POWER, SETP_RADIO, SETP_NETWORK, SETP_SYSTEM,
#if LS_HAS_SLIDES
       SETP_SCROLL,
#endif
       SETP_COUNT };

typedef struct {
    const char   *title;
    const char   *what;      /* the card's line under the title */
    uint8_t       hue;
    int           icon;
    const item_t *items;
    int           n;
    void (*panel)(tui_surface *sf, tui_rect r, uint8_t hue);
    int           panel_rows; /* the panel's height, borders in */
} set_page_t;

static int s_page = SETP_ROOT;

static const item_t QUICK_ITEMS[] = {
    { .label = "Volume",      .show = vol_show,     .next = vol_next,     .step = vol_step, .pct = vol_pct, .set = vol_set, .preview = vol_preview },
    { .label = "Brightness",  .show = bri_show,     .next = bri_next,     .step = bri_step, .pct = bri_pct, .set = bri_set, .preview = bri_preview },
    { .label = "Mute",        .show = mute_show,    .next = mute_next,    .on = mute_on, .warn = true },
    { .label = "Screen lock", .show = lock_show,    .next = lock_next },
    { .label = "Rotate lock", .show = rotlock_show, .next = rotlock_next, .on = rotlock_on },
};
/* The small square glass has no quick rows: its drop-down has them. */
static bool off_square(void) { return !ls_tui_is_square(); }
static bool is_square(void) { return ls_tui_is_square(); }
static const item_t DISPLAY_ITEMS[] = {
    { .label = "Rotate lock", .show = rotlock_show, .next = rotlock_next, .on = rotlock_on, .hidden = off_square },
    { .label = "Theme",     .show = theme_show, .next = theme_next, .opt = theme_opt },
    { .label = "Font",      .show = font_show,  .next = font_next, .opt = font_opt, .hidden = is_square },
    { .label = "Font",      .show = font_show,  .next = font_next, .hidden = off_square },
    { .label = "Daylight",  .show = day_show,   .next = day_next, .on = day_on },
    { .label = "Auto dim",  .show = dim_show,   .next = dim_next, .on = dim_on },
    { .label = "Dim after", .show = dimt_show,  .next = dimt_next, .step = dimt_step, .pct = dimt_pct, .opt = dimt_opt },
    { .label = "Screen off", .show = ls_lock_off_show, .next = ls_lock_off_next, .step = ls_lock_off_step },
    { .label = "Screensaver", .show = ls_saver_show, .next = ls_saver_next, .step = ls_saver_step },
    { .label = "Saver after", .show = ls_saver_after_show, .next = ls_saver_after_next, .step = ls_saver_after_step, .hidden = ls_saver_none },
    { .label = "Preview",     .show = ls_saver_preview_show, .next = ls_saver_preview, .hidden = ls_saver_none, .go = true, .half = true },
    { .label = "Lock PIN",   .show = ls_lock_pin_show, .next = ls_lock_pin_edit, .go = true, .half = true },
    { .label = "Remove PIN", .show = rmpin_show, .next = ls_lock_pin_remove, .hidden = no_pin, .warn = true, .half = true },
    { .label = "Lock when",  .show = ls_lock_when_show, .next = ls_lock_when_next, .step = ls_lock_when_step, .hidden = no_pin },
};
static const item_t SOUND_ITEMS[] = {
    { .label = "Boot sound",   .show = boot_show,   .next = boot_next, .opt = boot_opt },
    { .label = "Notify sound", .show = nsound_show, .next = nsound_next, .opt = nsound_opt },
    { .label = "Alert sound",  .show = ring_show,   .next = ring_next, .on = ring_on },
    { .label = "Vibrate",      .show = vibe_show,   .next = vibe_next, .on = vibe_on },
    { .label = "Voice",        .show = voice_show,  .next = voice_next, .go = true },
};
static bool no_keyboard(void) { return ls_tui_is_square() && !ls_tui_keys_shown(); }
static const item_t POWER_ITEMS[] = {
    { .label = "Power mode",     .show = pmode_show,    .next = pmode_next, .step = pmode_step, .opt = pmode_opt },
    { .label = "Watch keeps",    .show = pkeep_show,    .next = pkeep_next, .step = pkeep_step, .opt = pkeep_opt },
    { .label = "Keyboard light", .show = keylight_show, .next = keylight_next, .on = keylight_on, .hidden = no_keyboard },
    { .label = "Keyboard dim",   .show = keydim_show,   .next = keydim_next, .on = keydim_on, .hidden = no_keyboard },
    { .label = "Service 1", .show = svc_show_0, .next = svc_stop_0, .hidden = svc_hide_0, .warn = true },
    { .label = "Service 2", .show = svc_show_1, .next = svc_stop_1, .hidden = svc_hide_1, .warn = true },
    { .label = "Service 3", .show = svc_show_2, .next = svc_stop_2, .hidden = svc_hide_2, .warn = true },
    { .label = "Service 4", .show = svc_show_3, .next = svc_stop_3, .hidden = svc_hide_3, .warn = true },
};
/* Another app by its id. */
static void app_go(const char *id) { (void)ls_app_open_id(id); }
static void radios_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr("who has what")); }
static void radios_next(void) { app_go("radios"); }
static void pins_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr("header pins")); }
static void pins_next(void) { app_go("pins"); }
static const item_t RADIO_ITEMS[] = {
    { .label = "LoRa radio",  .show = loraport_show, .next = loraport_next },
    { .label = "LoRa module", .show = loramod_show,  .next = loramod_next },
    { .label = "Radios",      .show = radios_show,   .next = radios_next, .go = true, .half = true },
    { .label = "Pins",        .show = pins_show,     .next = pins_next, .go = true, .half = true },
};
/* Settings > GPS (the receiver runs from boot) and Auto data (packs for
   installed packs are refreshed on Wi-Fi; installing is the user's choice). */
static int  gpson_on(void) { return settings_get_gps_on(); }
static void gpson_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(gpson_on() ? "On" : "Off")); }
static void gpson_next(void)
{
    ls_args_t a = { .n = 1 };
    ls_val_t out;
    a.v[0].kind = LS_VAL_INT; a.v[0].i = !gpson_on();
    (void)ls_action_call("loc.gps", &a, &out, ls_quick_grant_builtin());
}
static int  autodata_on(void) { return settings_get_auto_data(); }
static void autodata_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr(autodata_on() ? "On" : "Off")); }
static void autodata_next(void) { settings_set_auto_data(!autodata_on()); }
/* Data packs: what the pack service says, and ENTER opens PACKS. */
static void packs_show(char *b, size_t n)
{
    ls_val_t v;
    snprintf(b, n, "%s", ls_value_read("packs.state", &v, NULL) && v.kind == LS_VAL_TEXT && v.s ? v.s : "--");
}
static void packs_next(void) { app_go("packs"); }
/* The network this board has joined, and LINK, where one is picked. */
static void wifi_show(char *b, size_t n)
{
    ls_val_t v;
    const bool have = ls_value_read("wifi.link", &v, NULL) && v.kind == LS_VAL_TEXT && v.s;
    snprintf(b, n, "%s", !have ? ls_tr("not in this build") : v.s[0] ? v.s : ls_tr("not joined"));
}
static void wifi_next(void) { app_go("link"); }
static const item_t NETWORK_ITEMS[] = {
    { .label = "Wi-Fi",             .show = wifi_show,   .next = wifi_next, .go = true },
    { .label = "Hotspot",           .show = ap_show,     .next = ap_next },
    { .label = "Update",            .show = update_show, .next = update_next, .go = true },
    { .label = "Update check", .show = updchk_show, .next = updchk_next, .on = updchk_on },
    { .label = "GPS",               .show = gpson_show,    .next = gpson_next,    .on = gpson_on },
    { .label = "Data packs",        .show = packs_show,    .next = packs_next,    .go = true },
    { .label = "Update packs",        .show = autodata_show, .next = autodata_next, .on = autodata_on },
};
/* SEND REPORT, the sheet DIAG has too: what goes, a note, to the team. */
static void report_show(char *b, size_t n) { snprintf(b, n, "%s", ls_report_offer_pending() ? "report waiting" : "send"); }
/* Time zone: AUTO (from the last fix), UTC, then the named zones, stepped
   with < > or ENTER; Clock: 12 or 24 hours. Both apply at once. */
static void tz_show(char *b, size_t n) { ls_tz_show(b, n); }
static void tz_step(int dir)
{
    const int n = ls_tz_count();
    ls_tz_set_choice((ls_tz_choice() + dir + n) % n);
}
static void tz_next(void) { tz_step(+1); }
static void clk_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tz_24h() ? "24 h" : "12 h"); }
static void clk_next(void) { ls_tz_set_24h(!ls_tz_24h()); }
static const char *const CLK_W[] = { "12 h", "24 h" };
PICK_FN(clk_opt, CLK_W[i], 2, ls_tz_24h(), ls_tz_set_24h(i))
/* Units: the one choice every app follows. AUTO is by where the board is. */
static const char *const UNIT_W[] = { "AUTO", "miles", "km" };
static int  unit_at(void) { const uint32_t u = settings_get_rec("wd_units", 2); return u == 1 ? 1 : u == 0 ? 2 : 0; }
static void unit_pick(int i) { settings_set_rec("wd_units", i == 1 ? 1 : i == 2 ? 0 : 2); }
PICK_FN(unit_opt, UNIT_W[i], 3, unit_at(), unit_pick(i))
static void unit_show(char *b, size_t n)
{
    const int at = unit_at();
    snprintf(b, n, at ? "%s" : "AUTO: %s", ls_tr(UNIT_W[at ? at : ls_units_imperial() ? 1 : 2]));
}
static void unit_next(void) { unit_pick((unit_at() + 1) % 3); }
static const item_t SYSTEM_ITEMS[] = {
    { .label = "Units",          .show = unit_show, .next = unit_next, .opt = unit_opt },
    { .label = "Clock",          .show = clk_show,  .next = clk_next, .opt = clk_opt, .half = true },
    { .label = "Language",       .show = lang_show, .next = lang_next, .opt = lang_opt, .half = true },
    { .label = "Time zone",      .show = tz_show,   .next = tz_next, .step = tz_step },
    { .label = "USB autoreboot", .show = usb_show,  .next = usb_next, .on = usb_on },
    { .label = "Bug report",     .show = report_show, .next = ls_report_sheet_open, .go = true, .half = true },
};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void panel_display(tui_surface *sf, tui_rect r, uint8_t hue);
static void panel_sound(tui_surface *sf, tui_rect r, uint8_t hue);
static void panel_power(tui_surface *sf, tui_rect r, uint8_t hue);
static void panel_radio(tui_surface *sf, tui_rect r, uint8_t hue);
static void panel_network(tui_surface *sf, tui_rect r, uint8_t hue);
static void panel_system(tui_surface *sf, tui_rect r, uint8_t hue);
#if LS_HAS_SLIDES
static void panel_scroll(tui_surface *sf, tui_rect r, uint8_t hue);
static const item_t SCROLL_ITEMS[] = {
    { .label = "Page scroll",    .show = swpage_show,  .next = swpage_next, .on = swpage_on },
    { .label = "Swipe back",     .show = swback_show,  .next = swback_next, .on = swback_on, .hidden = sw_fixed },
    { .label = "Drop-down",      .show = swdrop_show,  .next = swdrop_next, .on = swdrop_on, .hidden = sw_fixed },
    { .label = "Bottom buttons", .show = swkeys_show,  .next = swkeys_next, .on = swkeys_on, .hidden = sw_fixed },
    { .label = "Top tabs",       .show = swtabs_show,  .next = swtabs_next, .on = swtabs_on, .hidden = swtabs_away },
    { .label = "Pull",           .show = swreach_show, .next = swreach_next, .opt = swreach_opt },
    { .label = "Glide",          .show = swpace_show,  .next = swpace_next, .opt = swpace_opt },
};
#endif
static int wrap(tui_surface *sf, tui_rect box, int x, int y, int w, int rows, const char *t, uint8_t at);

static const set_page_t SET_PAGES[SETP_COUNT] = {
    [SETP_ROOT]    = { "SETTINGS", NULL, TUI_CYAN, LS_ICON_GEAR, QUICK_ITEMS, COUNT(QUICK_ITEMS), NULL },
    [SETP_DISPLAY] = { "DISPLAY", "theme, dim, lock", TUI_CYAN, LS_ICON_TERMINAL,
                       DISPLAY_ITEMS, COUNT(DISPLAY_ITEMS), panel_display, 18 },
    [SETP_SOUND]   = { "SOUND", "boot, voice, alerts", TUI_MAGENTA, LS_ICON_MUSIC,
                       SOUND_ITEMS, COUNT(SOUND_ITEMS), panel_sound, 8 },
    [SETP_POWER]   = { "POWER", "battery, power mode", TUI_GREEN, LS_ICON_POWER,
                       POWER_ITEMS, COUNT(POWER_ITEMS), panel_power, 20 },
    [SETP_RADIO]   = { "RADIO", "LoRa port and module", TUI_YELLOW, LS_ICON_RADIO,
                       RADIO_ITEMS, COUNT(RADIO_ITEMS), panel_radio, 8 },
    [SETP_NETWORK] = { "NETWORK", "hotspot, updates", TUI_BLUE, LS_ICON_WIRELESS,
                       NETWORK_ITEMS, COUNT(NETWORK_ITEMS), panel_network, 8 },
    [SETP_SYSTEM]  = { "SYSTEM", "language, clock, USB", TUI_WHITE, LS_ICON_CHIP,
                       SYSTEM_ITEMS, COUNT(SYSTEM_ITEMS), panel_system, 11 },
#if LS_HAS_SLIDES
    [SETP_SCROLL]  = { "SCROLL", "swipes, hide buttons", TUI_CYAN, LS_ICON_COMPASS,
                       SCROLL_ITEMS, COUNT(SCROLL_ITEMS), panel_scroll, 16 },
#endif
};
#if LS_HAS_SLIDES
#define N_CARDS (SETP_COUNT - 1 - !ls_slide_on())      /* SCROLL, the last, is for a screen that slides */
#else
#define N_CARDS (SETP_COUNT - 1)
#endif

/* What each row does, for the line under the rows when there is room. A '~'
   in front: the row says it already, and the words are only for FIND. */
static const struct { const char *label, *what; } HELP[] = {
    { "Wi-Fi", "The network this board has joined. Opens LINK, where one is picked and its password typed." },
    { "Units", "Miles, feet and Fahrenheit, or kilometres, metres and Celsius, in every app. AUTO goes by where the board is." },
    { "Time zone", "The clock everywhere. AUTO takes the zone from the GPS position." },
    { "Clock", "~The hour in the status bar and every log." },
    { "Screen off", "~How long after dimming the panel goes dark. Dark saves the most battery." },
    { "Lock PIN", "Digits that unlock the screen. Security for a lost board." },
    { "Lock when", "What asks for the PIN: a dark screen, a restart, or only Screen lock." },
    { "Remove PIN", "The board opens without digits again." },
    { "Swipe back", "~A pull from the left edge goes back." },
    { "Radios", "Which app holds which radio, and ALL OFF." },
    { "Pins", "What is wired to the header: GPIO, I2C, UART, SPI." },
    { "Bug report", "Sends how the board was doing to the people who fix it." },
    { "Volume", "~Speaker and headphone level for every app. Mute keeps the level." },
    { "Brightness", "~Panel backlight. Lower saves battery outdoors at night." },
    { "Mute", "~Silences the speaker without losing the volume." },
    { "Screen lock", "~Locks touch and keys until the unlock gesture." },
    { "Rotate lock", "Holds the screen the way it is when the board turns." },
    { "Theme", "~The colours every app is drawn in. On the desk it brings its window scheme." },
    { "Daylight", "A white theme for sunlight, over the chosen one." },
    { "Font", "~Cell font: bigger reads easier, smaller fits more." },
    { "Auto dim", "~Dims the panel when nothing has been touched for a while." },
    { "Dim after", "~How long before Auto dim turns the panel down." },
    { "Screensaver", "An installed screensaver app that opens on HOME when nothing has been touched. A touch closes it." },
    { "Saver after", "How long HOME sits untouched before the screensaver opens. Screen off still turns the panel dark." },
    { "Preview", "Opens the chosen screensaver now. A touch brings you back here." },
#if LS_HAS_SLIDES
    { "Page scroll", "HOME's pages follow a finger going sideways. QUICK and the buttons stay put." },
    { "Drop-down", "Pull from the top for brightness, volume, sleep, lock and the four tabs." },
    { "Bottom buttons", "Hidden, an app gets their rows and they come up from the bottom edge." },
    { "Top tabs", "Hidden, HOME, MESH, RADIOS and SET are on the drop-down." },
    { "Pull", "How far a slow pull goes before letting go opens it. A flick always does." },
    { "Glide", "How the rest of the way looks once the finger is off." },
#endif
    { "Boot sound", "~What plays when the board starts." },
    { "Voice", "Spoken callouts from the radio apps." },
    { "Alert sound", "~A sound for alerts that need attention." },
    { "Notify sound", "~The sound for ordinary notices." },
    { "Vibrate", "~All vibration: taps, alerts and detections." },
    { "Power mode", "FULL as set. SAVER: half brightness, dims at 30 s, 15 fps. WATCH: also dark after 20 s." },
    { "Watch keeps", "What runs while WATCH has the screen dark. A touch brings the rest back." },
    { "Keyboard light", "~Backlight of the keyboard, where there is one." },
    { "Keyboard dim", "Dims the keyboard light with the panel." },
    { "LoRa radio", "Which port the LoRa module answers on." },
    { "LoRa module", "The module type fitted to that port." },
    { "Language", "~Words on screen. Numbers and units stay as they are." },
    { "Hotspot", "The board's own Wi-Fi network, for the web pages. Tap twice for a new password." },
    { "USB autoreboot", "Restart when a PC flashes the board over USB." },
    { "Update", "~Check for and install new firmware over Wi-Fi." },
    { "Update check", "Daily looks for new firmware by itself; Off never does." },
    { "GPS", "On keeps the GPS running from power-up; Off leaves it to the apps that need it." },
    { "Data packs", "Pick the frequency data regions to keep on the card, or install everything near you in one tap." },
    { "Update packs", "On refreshes the data packs you installed when a newer list is out. Installing is your choice." },
};
static const char *help_for(const char *label)
{
    for (unsigned i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++)
        if (!strcmp(HELP[i].label, label)) return HELP[i].what;
    if (!strncmp(label, "Service", 7)) return "A native app's background service. A tap stops it.";
    return "A tap changes it.";
}

/* The list of every setting, narrowed by what is typed: its name first, then
   what it does, then apps of that name. */
static const set_page_t FIND_PAGE = { "FIND", NULL, TUI_YELLOW, LS_ICON_GEAR, NULL, 0, NULL, 0 };
EXT_RAM_BSS_ATTR static char s_find[24];
static bool s_typing;                          /* the on-screen keyboard is up for it */

static const set_page_t *page_get(void) { return s_page == SETP_FIND ? &FIND_PAGE : &SET_PAGES[s_page]; }

/* What the selection walks: on the first page the quick controls, then the
   cards, then FIND; on a page its rows that are showing. */
#define MAX_VIS 68
typedef struct { const item_t *it; int8_t page; int16_t app; } vis_t;      /* it NULL: an app */
EXT_RAM_BSS_ATTR static vis_t s_vis[MAX_VIS];
static int s_vis_n;

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool has(const char *hay, const char *w, int n)
{
    for (; hay && *hay; hay++) {
        int i = 0;
        while (i < n && low(hay[i]) == low(w[i])) i++;
        if (i == n) return true;
    }
    return false;
}
static bool starts(const char *s, const char *w)
{
    while (*w && low(*s) == low(*w)) { s++; w++; }
    return !*w;
}
/* Every word typed is somewhere in the three. */
static bool found(const char *a, const char *b, const char *c)
{
    for (const char *w = s_find; *w;) {
        while (*w == ' ') w++;
        int n = 0;
        while (w[n] && w[n] != ' ') n++;
        if (n && !has(a, w, n) && !has(b, w, n) && !has(c, w, n)) return false;
        w += n;
    }
    return true;
}
static void vis_add(const item_t *it, int page, int app)
{
    if (s_vis_n < MAX_VIS) s_vis[s_vis_n++] = (vis_t){ it, (int8_t)page, (int16_t)app };
}
static bool shown(const item_t *it) { return !it->hidden || !it->hidden(); }

static void visible_refresh(void)
{
    s_vis_n = 0;
    /* the service rows come from the last snapshot the draw took, so a key
       acts on the row that was on the glass, not on one shifted since */
    if (s_page != SETP_FIND) {
        const set_page_t *pg = page_get();
        for (int i = 0; i < pg->n; i++) if (shown(&pg->items[i])) vis_add(&pg->items[i], s_page, -1);
        return;
    }
    const int typed = (int)strlen(s_find);
    for (int pass = 0; pass < (typed ? 3 : 1); pass++)          /* starts with it, has it, is about it */
        for (int p = 0; p <= N_CARDS; p++)
            for (int i = 0; i < SET_PAGES[p].n; i++) {
                const item_t *it = &SET_PAGES[p].items[i];
                const char *own = ls_tr(it->label);
                const int rank = typed && (starts(own, s_find) || starts(it->label, s_find)) ? 0
                               : found(it->label, own, NULL) ? (typed ? 1 : 0)
                               : found(it->label, help_for(it->label), SET_PAGES[p].title) ? 2 : 3;
                if (rank == pass && shown(it)) vis_add(it, p, -1);
            }
    for (int k = 0; s_find[0] && s_find[1] && k < ls_app_count(); k++) {
        const ls_app_t *a = ls_app_at(k);
        if (a && a->name && a->id && strcmp(a->id, "set") && found(a->name, a->sub, NULL)) vis_add(NULL, 0, k);
    }
}
#define E_FIND (s_vis_n + N_CARDS)                /* the first page's last stop */
static int entries(void) { visible_refresh(); return s_page == SETP_ROOT ? E_FIND + 1 : s_vis_n; }

static int  s_first;                           /* the list's first row on the glass */
static bool s_follow;                          /* a key moved the selection: bring it on */
static ls_drag_scroll_t s_drag;

static void page_open(int p)
{
    const int from = s_page;
    s_page = p;
    s_sel = s_first = 0;
    visible_refresh();
    /* Back on the first page with the card that was open selected. */
    if (p == SETP_ROOT && from != SETP_ROOT) s_sel = from == SETP_FIND ? E_FIND : COUNT(QUICK_ITEMS) + from - 1;
}

static void find_typed(const char *t)
{
    snprintf(s_find, sizeof(s_find), "%s", t);
    s_sel = s_first = 0;
}
static void find_open(bool by_hand)
{
    if (s_page != SETP_FIND) { s_find[0] = 0; page_open(SETP_FIND); }
    if (by_hand && !ls_tui_keys_shown()) {
        ls_keyboard_open_lower("FIND A SETTING", s_find, (int)sizeof(s_find) - 1, find_typed);
        s_typing = true;
    }
}

/* ---- drawing --------------------------------------------------------------- */


/* page < 0: row `item` of the list; page > 0: opens it, on its row `item`. */
typedef struct { tui_rect r; int item; int page; } hit_t;
EXT_RAM_BSS_ATTR static hit_t s_hit[80];
static int      s_hit_n;
static tui_rect s_back, s_findkey;
EXT_RAM_BSS_ATTR static tui_rect s_dec[MAX_VIS], s_inc[MAX_VIS];
/* The answers of the choices on the glass. */
EXT_RAM_BSS_ATTR static struct { tui_rect r; int8_t k, i; } s_ans[72];
static int s_ans_n;

static void hit_add(tui_rect r, int item, int page)
{
    if (s_hit_n < (int)(sizeof(s_hit) / sizeof(s_hit[0]))) s_hit[s_hit_n++] = (hit_t){ r, item, page };
}

static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32); }

/* The wide Sound pane is made odd in draw_page. Upright and square
   panes have the parity of the grid, regardless of font and insets. */
static bool sound_split(const tui_surface *sf)
{
    return !ls_tui_is_wide() && !(sf->w & 1);
}

/* A choice whole: every answer a key, the one in force lit. False when they
   do not fit `f`; the row then steps with < and >. */
static bool answers_draw(tui_surface *sf, tui_rect f, const item_t *it, int k, uint8_t hue)
{
    const char *w[12], *t;
    uint8_t end[4] = {0};
    int n = 0, lines = 1, used = 0;
    while (n < 12 && it->opt(OPT_NAME, n, &t)) {
        w[n] = ls_tr(t);
        const int len = (int)strlen(w[n]) + 2;
        if (used && used + 1 + len > f.w) {
            end[lines - 1] = (uint8_t)n;
            if (++lines > 4) return false;
            used = 0;
        }
        used += (used ? 1 : 0) + len;
        if (used > f.w) return false;
        n++;
    }
    if (n < 2 || lines > f.h || s_ans_n + n > (int)(sizeof(s_ans) / sizeof(s_ans[0]))) return false;
    end[lines - 1] = (uint8_t)n;
    const int at = it->opt(OPT_AT, 0, NULL);
    const uint8_t text = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    for (int l = 0, i = 0; l < lines; l++) {
        const int in = end[l] - i, y = f.y + f.h * l / lines, h = f.y + f.h * (l + 1) / lines - y;
        int spare = f.w - (in - 1), x = f.x;
        if (s_page == SETP_SOUND && lines == 1) {
            for (int j = 0; j < in; j++, i++) {
                const tui_rect r = ls_key_slot(f, in, j);
                const int split = ls_key_split(f.w, in, j);
                const char *label = w[i];
                if ((int)strlen(label) > ls_key_room(r,split) && !strcmp(label, "RADIO KEY")) label = "RF KEY";
                ls_key_paint(sf, r, label, NULL, HUE_HI(hue), i == at, "setting", split);
                s_ans[s_ans_n].r = r; s_ans[s_ans_n].k = (int8_t)k; s_ans[s_ans_n++].i = (int8_t)i;
            }
            continue;
        }
        for (int j = i; j < end[l]; j++) spare -= (int)strlen(w[j]) + 2;
        for (int j = 0; j < in; j++, i++) {
            const int len = (int)strlen(w[i]) + 2 + spare * (j + 1) / in - spare * j / in;
            const tui_rect r = tui_rect_make(x, y, len, h);
            if (i == at) tui_fill(sf, r, ' ', ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, HUE_HI(hue))));
            else ls_fill_dither(sf, r, LS_DITHER_LIGHT, hue);
            tui_put_str(sf, r, x + (len - (int)strlen(w[i])) / 2, y + (h - 1) / 2, w[i],
                        i == at ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, HUE_HI(hue))) : text);
            s_ans[s_ans_n].r = r; s_ans[s_ans_n].k = (int8_t)k; s_ans[s_ans_n++].i = (int8_t)i;
            x += len + 1;
        }
    }
    return true;
}

/* One row's value in `f`: every answer of a choice, a meter between < and >
   for a level, a choice between < and >, a lit face for a switch, or the
   words. Fills the step keys' rects for the touch. */
static void short_value(const item_t *it, char *v, size_t n, int room);
static void value_draw(tui_surface *sf, tui_rect f, const item_t *it, int k, uint8_t hue, bool sel)
{
    char buf[64];
    const uint8_t words = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const int x = f.x, y = f.y + (f.h - 1) / 2, w = f.w;
    s_dec[k].w = s_inc[k].w = 0;
    if (w < 4) return;
    if (it->opt && w >= 16 && answers_draw(sf, f, it, k, hue)) return;
    it->show(buf, sizeof(buf));
    if ((it->step || it->opt) && w >= 16) {
        const uint8_t key = sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, HUE_HI(hue))) : ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, hue));
        const int kw = w >= 30 ? 7 : 3;
        s_dec[k] = tui_rect_make(x, f.y, kw, f.h);
        s_inc[k] = tui_rect_make(x + w - kw, f.y, kw, f.h);
        tui_fill(sf, s_dec[k], ' ', key);
        tui_fill(sf, s_inc[k], ' ', key);
        tui_put_char(sf, f, x + kw / 2, y, '<', key);
        tui_put_char(sf, f, x + w - kw + kw / 2, y, '>', key);
        int tw = (int)strlen(buf);
        const int ix = x + kw + 1, iw = w - 2 * kw - 2;
        if (it->pct && !it->opt) {
            /* the meter, then the figure */
            const int mw = iw - tw - 1;
            if (mw >= 6) ls_meter_ascii(sf, f, ix, y, mw, it->pct() / 100.0f, HUE_HI(hue));
            tui_put_str(sf, f, ix + (mw >= 6 ? mw + 1 : 0), y, buf, words);
        } else {
            if (tw > iw) { short_value(it, buf, sizeof(buf), iw); tw = (int)strlen(buf); }
            tui_put_str(sf, tui_rect_make(ix, y, iw, 1), ix + (iw > tw ? (iw - tw) / 2 : 0), y, buf, ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
        }
        return;
    }
    if (s_page == SETP_SOUND && it->show == voice_show) {
        char label[68];
        snprintf(label, sizeof(label), "%s >", buf);
        ls_key_face(sf, f, label, NULL, HUE_HI(hue), sel, "setting");
        return;
    }
    if (it->on) {
        const bool on = it->on() != 0;
        lower(buf);
        if ((int)strlen(buf) > w) snprintf(buf, sizeof(buf), "%s", ls_tr(on ? "on" : "off"));
        /* on is green; for a warning switch (mute) on is red and off is
           the good state, green */
        const uint8_t face = on ? TUI_ATTR(TUI_BLACK, it->warn ? (TUI_RED | TUI_BRIGHT) : (TUI_GREEN | TUI_BRIGHT))
                           : it->warn ? TUI_ATTR(TUI_BLACK, TUI_GREEN)
                                      : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT);
        const int pw = f.h == 1 && w > 24 ? (int)strlen(buf) + 4 : w, tw = (int)strlen(buf);
        const tui_rect p = tui_rect_make(x + w - pw, f.y, pw, f.h);
        if (s_page == SETP_SOUND && p.h >= 3) {
            const int side = sound_split(sf) ? (it->on == ring_on ? 1 : -1) : 0;
            tui_rect key = p;
            int cw;
            ls_tui_geometry(NULL,NULL,&cw,NULL);
            if (cw<=0 || cw>15) cw=10;
            if (side < 0) { --key.x; ++key.w; }
            if (side > 0) ++key.w;
            ls_key_paint(sf, key, buf, NULL, it->warn ? TUI_RED|TUI_BRIGHT : TUI_GREEN|TUI_BRIGHT,
                         on, "setting", side < 0 ? cw/2 : side > 0 ? (cw/2)<<4 : 0);
        } else {
            tui_fill(sf, p, ' ', face);
            tui_put_str(sf, p, p.x + (pw > tw ? (pw - tw) / 2 : 0), y, buf, face);
        }
        return;
    }
    if ((int)strlen(buf) > w - (it->go ? 2 : 0)) short_value(it, buf, sizeof(buf), w - (it->go ? 2 : 0));
    const int tw = (int)strlen(buf) + (it->go ? 2 : 0);
    const int tx = x + (w > tw ? w - tw : 0);
    tui_put_str(sf, tui_rect_make(x, y, it->go ? w - 2 : w, 1), tx, y, buf, it->warn ? ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)) : words);
    if (it->go) tui_put_str(sf, f, x + w - 1, y, ">", ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
}

/* A setting as a box to press: the label on its top rule, the value inside.
   In FIND the rule also says which page it lives on. */
static void lv_draw(tui_surface *sf, tui_rect a, const item_t *it, int i, uint8_t hue);
/* 0 volume, 1 brightness, -1 anything else: the two that are sliders wherever they stand. */
static int lv_of(const item_t *it) { return it == &QUICK_ITEMS[0] ? 0 : it == &QUICK_ITEMS[1] ? 1 : -1; }
static void row_draw(tui_surface *sf, tui_rect a, int k, uint8_t hue, bool sel)
{
    const item_t *it = s_vis[k].it;
    if (lv_of(it) >= 0 && a.h >= 5 && !ls_tui_compact()) { lv_draw(sf, a, it, lv_of(it), hue); return; }
    const ls_app_t *app = it ? NULL : ls_app_at(s_vis[k].app);
    if (!it && !app) return;
    /* The square shares one rule between adjoining three-row faces. */
    tui_rect frame = a;
    if (s_page == SETP_SOUND && a.h == 4 && a.y + a.h < sf->h) ++frame.h;
    ls_panel_box(sf, frame, NULL, sel ? HUE_HI(hue) : hue);
    char lb[40];
    const char *whole = it ? ls_tr(it->label) : app->name;
    snprintf(lb, sizeof(lb), (int)strlen(whole) + 2 > a.w - 2 ? "%s" : " %s ", whole);
    if ((int)strlen(lb) > a.w - 2) {                     /* "Screen lock" in a narrow box is "Screen" */
        snprintf(lb, sizeof(lb), " %s", whole);
        char *sp = strchr(lb + 1, ' ');
        if (sp) sp[1] = 0;
    }
    tui_put_str(sf, a, a.x + 1, a.y, lb, sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, HUE_HI(hue))) : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (s_page == SETP_FIND) {
        const char *from = it ? ls_tr(SET_PAGES[s_vis[k].page].title) : ls_tr("APP");
        const int n = (int)strlen(from);
        if (n + (int)strlen(lb) + 6 < a.w) tui_put_str(sf, a, a.x + a.w - n - 2, a.y, from, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    }
    tui_rect f = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (s_page == SETP_SOUND && a.h >= 4) {
        f.h = a.h >= 7 ? 5 : a.h >= 5 ? 4 : 3;
        if (it && it->on == ring_on && !sound_split(sf)) ++f.w;
        if (it && it->show == voice_show) { value_draw(sf, f, it, k, hue, sel); return; }
    }
    if (f.h < 1) return;
    if (it && it->opt) {
        /* the row's own word for it when that says more than the lit key */
        char v[64];
        const char *t = "";
        it->show(v, sizeof(v));
        (void)it->opt(OPT_NAME, it->opt(OPT_AT, 0, NULL), &t);
        const int n = (int)strlen(v);
        if (s_page != SETP_FIND && n > (int)strlen(t) + 2 && n + (int)strlen(lb) + 6 < a.w)
            tui_put_str(sf, a, a.x + a.w - n - 2, a.y, v, ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
        value_draw(sf, f, it, k, hue, sel);
        return;
    }
    if (sel && !(it && it->on)) ls_fill_dither(sf, f, LS_DITHER_LIGHT, hue);
    if (it) { value_draw(sf, it->step || it->on ? f : tui_rect_make(f.x + 1, f.y, f.w - 2, f.h), it, k, hue, sel); return; }
    const char *sub = app->sub ? app->sub : "";
    const int y = f.y + (f.h - 1) / 2, n = (int)strlen(sub);
    tui_put_str(sf, tui_rect_make(f.x, y, f.w - 4, 1), n < f.w - 4 ? f.x + f.w - 4 - n : f.x, y, sub, LS_ATTR_DIM);
    tui_put_char(sf, f, f.x + f.w - 2, y, '>', ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
}

/* ---- the level sliders ------------------------------------------------------
   Volume and brightness on the radio pages' own control (ls_level.h): a long
   travel to drag, a thin - and + at its ends, none beside a keyboard. */
EXT_RAM_BSS_ATTR static ls_level_t s_lvl[2];
static tui_rect s_lv[2];
EXT_RAM_BSS_ATTR static ls_levels_t s_two;           /* both on one slider, where two do not fit */

static void lv_draw(tui_surface *sf, tui_rect a, const item_t *it, int i, uint8_t hue)
{
    char v[12];
    snprintf(v, sizeof(v), "%d%%", it->pct());
    int h = a.h - 1 < 7 ? a.h - 1 : 7;
    while (h > 3 && ls_level_pitch(h) > a.h) h--;      /* the rest of the box is the gap to the next one */
    ls_level_draw(&s_lvl[i], sf, tui_rect_make(a.x, a.y, a.w, h), it->label, v, it->pct() / 100.0f, hue, true);
    s_lv[i] = a;
}

/* A finger that went down on a slider and moves along it: the level follows
   it each frame, heard or seen at once and saved once, by `set`, when it
   lifts. Every frame, against the sliders the last frame drew, so a page
   without them has none to take but a drag still sees its lift. */
static void lv_follow(const item_t *items)
{
    for (int i = 0; i < 2; i++) {
        if (!s_lv[i].w) s_lvl[i].bar = tui_rect_make(0, -1, 0, 0);
        float f;
        const int ev = ls_level_follow(&s_lvl[i], &f);
        if (ev == LS_SLIDER_IDLE) continue;
        const int level = (int)(f * 100.0f + 0.5f);
        if (s_page == SETP_ROOT) s_sel = i;
        if (ev == LS_SLIDER_MOVE) items[i].preview(level);
        else items[i].set(level);
    }
}

/* A tap on a slider: - and + step, the travel sets. True when it was one. */
static bool lv_touch(int i, const item_t *it, int col, int row)
{
    if (!s_lv[i].w || !tui_rect_contains(s_lv[i], col, row)) return false;
    int step;
    float f;
    if (ls_level_touch(&s_lvl[i], col, row, &step, &f)) {
        if (step) it->step(step);
        else if (f >= 0) it->set((int)(f * 100.0f + 0.5f));
    }
    return true;
}

/* A setting as one line, label left and value right, for a desk and a small pane. */
static void line_draw(tui_surface *sf, tui_rect a, int k, uint8_t hue, bool sel)
{
    const item_t *it = s_vis[k].it;
    const ls_app_t *app = it ? NULL : ls_app_at(s_vis[k].app);
    if (!it && !app) return;
    const char *label = it ? ls_tr(it->label) : app->name;
    if (sel) tui_fill(sf, a, ' ', ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE, TUI_BLUE)));
    tui_put_str(sf, a, a.x + 1, a.y, label,
                sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE)) : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    int lw = 19;
    /* a narrow row gives a words value the room a short name leaves, so
       "Terminal Bay" is not cut to "Terminal B"; a step row keeps
       the column, so its keys line up */
    if (a.w < 36 && (!it || !it->step)) {
        const int l = (int)strlen(label) + 2;
        if (l < lw) lw = l;
    }
    const tui_rect f = tui_rect_make(a.x + lw, a.y, a.w - lw - 1, 1);
    if (it) value_draw(sf, f, it, k, hue, sel);
    else tui_put_str(sf, f, f.x, f.y, app->sub ? app->sub : "", LS_ATTR_DIM);
}

/* `rows` rows on the glass of the s_vis_n there are, one a line, from s_first. */
static int lines_first(int rows)
{
    if (s_sel < s_first) s_first = s_sel;
    if (s_sel >= s_first + rows) s_first = s_sel - rows + 1;
    if (s_first > s_vis_n - rows) s_first = s_vis_n - rows;
    if (s_first < 0) s_first = 0;
    return s_first;
}

/* ---- the live panels: what the settings on the page act on, read now --- */

static void kv(tui_surface *sf, tui_rect r, int x, int y, const char *k, const char *v, uint8_t hue)
{
    tui_put_str(sf, r, x, y, k, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    const int room = r.x + r.w - x - (int)strlen(v) - 1;
    int tab = room < 11 ? room : 11;
    if (tab <= (int)strlen(k)) tab = (int)strlen(k) + 1;
    tui_put_str(sf, r, x + tab, y, v, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
}

/* What the panel does when it is left alone: how bright, for how long, from
   the settings under it. */
static void idle_art(tui_surface *sf, tui_rect r, uint8_t hue)
{
    const int dim = display_ctl_autodim_enabled() ? display_ctl_autodim_timeout() : 0;
    const int off = dim ? ls_lock_off_secs() : 0;
    const int full = display_ctl_get_user(), h = r.h - 1, base = r.y + h;
    const int x1 = dim ? r.w * 2 / 5 : r.w, x2 = off ? r.w * 3 / 4 : r.w;
    for (int x = 0; x < r.w; x += 2) {
        const int pct = x < x1 ? full : x < x2 ? (full < 20 ? full : 20) : 0;
        const int up = (pct * h + 99) / 100;
        const uint8_t at = ls_ink_hue(TUI_ATTR(x < x1 ? HUE_HI(hue) : hue, TUI_BLACK));
        for (int i = 0; i < up; i++) tui_put_char(sf, r, r.x + x, base - 1 - i, x < x1 ? LS_TUI_SHADE_FULL : LS_TUI_SHADE_50, at);
        if (!up) tui_put_char(sf, r, r.x + x, base - 1, '.', LS_ATTR_FAINT);
    }
    char v[32];
    tui_put_str(sf, r, r.x, base, ls_tr(dim ? "now" : "stays bright"), LS_ATTR_DIM);
    if (dim) {
        snprintf(v, sizeof(v), dim < 60 ? "%d s" : "%d min", dim < 60 ? dim : dim / 60);
        tui_put_str(sf, r, r.x + x1, base, v, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        const int t = dim + off;
        if (off) snprintf(v, sizeof(v), t < 60 ? "%d s" : t % 60 ? "%d:%02d" : "%d min", t < 60 ? t : t / 60, t % 60);
        if (off) tui_put_str(sf, r, r.x + x2, base, v, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
}

static void panel_display(tui_surface *sf, tui_rect r, uint8_t hue)
{
    const ls_tui_theme_t *t = ls_tui_get_theme();
    tui_put_str(sf, r, r.x, r.y, t && t->name ? t->name : "?", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    /* the blurb wraps to a second line where the panel has one, not cut */
    const int dl = t && t->desc && r.h >= 5 ? wrap(sf, r, r.x, r.y + 1, r.w, r.h >= 6 ? 2 : 1, t->desc, LS_ATTR_DIM) : 0;
    /* The theme's sixteen colours: the dim ones over the bright. */
    const int sw = r.w / 8 > 4 ? 4 : r.w / 8;
    const int sy = r.y + 1 + dl;
    for (int i = 0; i < 16 && sw >= 1; i++)
        for (int k = 0; k < sw; k++)
            tui_put_char(sf, r, r.x + (i % 8) * sw + k, sy + i / 8,
                         k == sw - 1 ? ' ' : LS_TUI_SHADE_FULL, ls_ink_hue(TUI_ATTR(i, TUI_BLACK)));
    const int y = sy + 3, h = r.y + r.h - y;
    if (h >= 4) idle_art(sf, tui_rect_make(r.x, y, r.w, h > 8 ? 8 : h), hue);
}

#if LS_HAS_SLIDES
/* The screen as a finger finds it: what is on the glass, what each edge pulls
   in, and how long the last swipes took to answer. */
static void panel_scroll(tui_surface *sf, tui_rect r, uint8_t hue)
{
    const ls_slide_opts_t o = ls_slide_opts();
    const bool keys = ls_btn_deck_on(), wide = r.w >= 44;
    const uint8_t rim = ls_ink_hue(TUI_ATTR(TUI_WHITE, TUI_BLACK)), off = LS_ATTR_DIM;
    const uint8_t drop = ls_ink_hue(TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)), page = ls_ink_hue(TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK));
    const uint8_t from = ls_ink_hue(TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)), there = ls_ink_hue(TUI_ATTR(TUI_GREEN, TUI_BLACK));
    int h = r.h < 11 ? r.h : 11;
    if (h < 7) return;
    const int w = wide ? 26 : r.w < 30 ? r.w : 30, x = r.x + (wide ? 1 : (r.w - w) / 2), y = r.y;
    char row[40];
    for (int i = 0; i < h; i++) {                /* the glass */
        const bool end = i == 0 || i == h - 1;
        memset(row, end ? '-' : ' ', (size_t)w); row[0] = row[w - 1] = end ? '+' : '|'; row[w] = 0;
        tui_put_str(sf, r, x, y + i, row, rim);
    }
    const int mid = x + w / 2;
    if (o.show_tabs || o.no_drop) tui_put_str(sf, r, x + 2, y + 1, w >= 26 ? "HOME MESH RADIOS SET" : "HOME MESH", there);
    if (!keys) tui_put_str(sf, r, mid - 7, y + h - 2, "[ KEY ] [ KEY ]", there);
    tui_put_str(sf, r, mid - 5, y, o.no_drop ? "----------" : "==========", o.no_drop ? off : drop);
    for (int i = 0; i < 2; i++) tui_put_str(sf, r, mid - 1, y + 2 + i, i ? "\\/" : "||", o.no_drop ? off : drop);
    if (keys) {
        tui_put_str(sf, r, mid - 5, y + h - 1, "==========", from);
        for (int i = 0; i < 2; i++) tui_put_str(sf, r, mid - 1, y + h - 3 + i, i ? "||" : "/\\", from);
    }
    const int m = y + h / 2;                     /* sideways, as far as a slow pull must go */
    const int run = o.reach == 1 ? 3 : o.reach == 2 ? 9 : 6;
    for (int k = 0; k < 2; k++) {
        const int a = k ? x + w - 3 : x + 2, d = k ? -1 : 1;
        for (int i = 0; i < run; i++) tui_put_char(sf, r, a + d * i, m, i == run - 1 ? (k ? '<' : '>') : '-', o.no_pages ? off : page);
    }
    const uint32_t us = ls_slide_lag_us();
    char v[24];
    if (us && us < 1000000) snprintf(v, sizeof(v), "%lu.%lu ms", (unsigned long)(us / 1000), (unsigned long)(us % 1000 / 100));
    else snprintf(v, sizeof(v), "%s", ls_tr("no swipe yet"));
    if (!wide) {                                 /* under the glass, as many as there are rows for */
        int at = y + h + (r.h > h + 1);
        const int end = r.y + r.h;
        if (at < end) kv(sf, r, x, at, ls_tr("ANSWERS IN"), v, hue);
        if (us && at + 1 < end) ls_meter_ascii(sf, r, x, at + 1, w, us > 50000 ? 1.0f : us / 50000.0f, HUE_HI(us < 17000 ? TUI_GREEN : us < 34000 ? TUI_YELLOW : TUI_RED));
        at += 3;
        if (at < end) kv(sf, r, x, at, ls_tr("FROM ABOVE"), ls_tr(o.no_drop ? "off" : "drop-down"), hue);
        if (at + 1 < end) kv(sf, r, x, at + 1, ls_tr("SIDEWAYS"), ls_tr(o.no_pages ? "off" : "HOME pages"), hue);
        if (at + 2 < end) kv(sf, r, x, at + 2, ls_tr("FROM BELOW"), ls_tr(keys ? "app buttons" : "off"), hue);
        return;
    }
    const int tx = x + w + 3, tw = r.x + r.w - tx;
    kv(sf, r, tx, y + 1, ls_tr("FROM ABOVE"), ls_tr(o.no_drop ? "off" : "drop-down"), hue);
    kv(sf, r, tx, y + 3, ls_tr("SIDEWAYS"), ls_tr(o.no_pages ? "off" : "HOME pages"), hue);
    kv(sf, r, tx, y + 5, ls_tr("FROM BELOW"), ls_tr(keys ? "app buttons" : "off"), hue);
    kv(sf, r, tx, y + 7, ls_tr("ANSWERS IN"), v, hue);
    if (us && h > 9 && tw > 8) ls_meter_ascii(sf, r, tx, y + 8, tw - 2, us > 50000 ? 1.0f : us / 50000.0f, HUE_HI(us < 17000 ? TUI_GREEN : us < 34000 ? TUI_YELLOW : TUI_RED));
}
#endif

static void panel_sound(tui_surface *sf, tui_rect r, uint8_t hue)
{
    char v[32];
    const bool muted = audio_is_muted();
    snprintf(v, sizeof(v), "%d %%", audio_volume_get());
    tui_put_str(sf, r, r.x, r.y, ls_tr("VOLUME"), ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    ls_meter_ascii(sf, r, r.x + 7, r.y, r.w - 14 > 6 ? r.w - 14 : 6, audio_volume_get() / 100.0f,
                   muted ? (TUI_BLACK | TUI_BRIGHT) : HUE_HI(hue));
    tui_put_str(sf, r, r.x + r.w - 6, r.y, v, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (r.h >= 2)
        tui_put_str(sf, r, r.x, r.y + 1, ls_tr(muted ? "MUTED" : "sound on"),
                    ls_ink_hue(TUI_ATTR(muted ? (TUI_RED | TUI_BRIGHT) : (TUI_GREEN | TUI_BRIGHT), TUI_BLACK)));
    if (r.h >= 3) { voice_show(v, sizeof(v)); kv(sf, r, r.x, r.y + 2, ls_tr("VOICE"), v, hue); }
    if (r.h >= 4) { boot_show(v, sizeof(v)); kv(sf, r, r.x, r.y + 3, ls_tr("BOOT"), v, hue); }
}

/* The pack drawn as a cell: filled to the charge, green to red. */
/* Art (the battery, the current graph) on the desk: its rows are black
   glass and its inks its own, the same in every scheme. */
static uint8_t art_ink(uint8_t a) { return ls_dui_desk() ? a : ls_ink_hue(a); }
static void art_ground(tui_surface *sf, tui_rect r)
{
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) ls_dui_art_ground(sf, r);
#else
    (void)sf; (void)r;
#endif
}

static void battery_art(tui_surface *sf, tui_rect r, int x, int y, int w, int pct, bool charging)
{
    if (w < 6) return;
    art_ground(sf, tui_rect_intersect(r, tui_rect_make(x, y, w, 3)));
    const uint8_t fill = pct > 50 ? (TUI_GREEN | TUI_BRIGHT) : pct > 20 ? (TUI_YELLOW | TUI_BRIGHT) : (TUI_RED | TUI_BRIGHT);
    const uint8_t edge = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const int in = w - 3, lit = (pct * in + 50) / 100;
    ls_box_put(sf, r, x, y, LS_BOX_DR, edge);
    ls_box_put(sf, r, x, y + 2, LS_BOX_UR, edge);
    for (int c = 1; c <= in; c++) { ls_box_put(sf, r, x + c, y, LS_BOX_H, edge); ls_box_put(sf, r, x + c, y + 2, LS_BOX_H, edge); }
    ls_box_put(sf, r, x + in + 1, y, LS_BOX_DL, edge);
    ls_box_put(sf, r, x + in + 1, y + 2, LS_BOX_UL, edge);
    ls_box_put(sf, r, x, y + 1, LS_BOX_V, edge);
    ls_box_put(sf, r, x + in + 1, y + 1, LS_BOX_V, edge);
    tui_put_char(sf, r, x + in + 2, y + 1, LS_TUI_SHADE_FULL, edge);
    for (int c = 0; c < in; c++)
        tui_put_char(sf, r, x + 1 + c, y + 1, c < lit ? LS_TUI_SHADE_FULL : LS_TUI_SHADE_25,
                     art_ink(TUI_ATTR(c < lit ? fill : LS_FAINT_FG, TUI_BLACK)));
    if (charging) tui_put_char(sf, r, x + 1 + in / 2, y + 1, '+', TUI_ATTR(TUI_BLACK, fill));
}

static void panel_power(tui_surface *sf, tui_rect r, uint8_t hue)
{
    ls_gauge_t g;
    char v[48];
    const bool have = ls_gauge_get(&g) && g.present;
    if (have && r.h >= 3) {
        const int ma = g.milliamps;
        /* Hours from the shown percent of the gauge's capacity, so the two
           figures agree; the gauge's own remaining count is not trusted. */
        if (!g.plugged && ma < -5 && g.full_mah)
            snprintf(v, sizeof(v), "%d mA  ~%.1f h", ma, (double)g.full_mah * g.percent / 100.0 / (double)(-ma));
        else if (g.volts_only)
            snprintf(v, sizeof(v), "%d.%02d V %s", g.millivolts / 1000, g.millivolts / 10 % 100, ls_tr(g.charging ? "charging" : g.plugged ? "on USB" : ""));
        else if (g.plugged && !g.charging && ma > -5 && ma < 5)
            snprintf(v, sizeof(v), "%s", ls_tr(g.full ? "on USB, full" : "on USB"));
        else
            snprintf(v, sizeof(v), "%+d mA %s", ma, ls_tr(g.charging ? "charging" : g.full ? "on USB, full" : g.plugged ? "on USB" : ""));
        /* The battery gives way to the words beside it. */
        int bw = r.w / 2 > 18 ? 18 : r.w / 2;
        int left = r.w - 7;
        for (const char *c = v; *c; c++) left -= (*c & 0xc0) != 0x80;
        if (bw > left) bw = left < 8 ? 8 : left;
        battery_art(sf, r, r.x, r.y, bw, g.percent, g.charging);
        tui_put_str(sf, r, r.x + bw + 7, r.y + 1, v, ls_ink_hue(TUI_ATTR(ma < 0 ? HUE_HI(hue) : (TUI_CYAN | TUI_BRIGHT), TUI_BLACK)));
        snprintf(v, sizeof(v), "%u%%", (unsigned)g.percent);
        tui_put_str(sf, r, r.x + bw + 2, r.y + 1, v, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    } else {
        tui_put_str(sf, r, r.x, r.y, ls_tr("no battery gauge on this board"), LS_ATTR_DIM);
    }
    const int y = r.y + (have ? 3 : 1);
    int wl = 1;
    if (y < r.y + r.h) {
        snprintf(v, sizeof(v), "%s", ls_tr(ls_power_mode_name(ls_power_mode())));
        tui_put_str(sf, r, r.x, y, ls_tr("MODE"), ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
        tui_put_str(sf, r, r.x + 5, y, v, TUI_ATTR(TUI_BLACK, HUE_HI(hue)));
        /* what the mode does, wrapped to a second line rather than cut */
        const int wx = r.x + 6 + (int)strlen(v);
        wl = wrap(sf, r, wx, y, r.x + r.w - wx, 2, ls_tr(ls_power_mode_what(ls_power_mode())), LS_ATTR_DIM);
        if (wl < 1) wl = 1;
    }
    if (y + wl < r.y + r.h && ls_power_mode() == LS_PWR_WATCH) {
        snprintf(v, sizeof(v), ls_tr("dark keeps %s"), ls_tr(ls_power_keep_name(ls_power_keep())));
        tui_put_str(sf, r, r.x + 5, y + wl, v, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    /* The last hour of current draw, a braille column a minute pair:
       what a mode change actually bought. */
    const int gy = y + 3, gh = r.y + r.h - gy - 1;
    if (gh < 2 || r.w < 20 || (have && g.volts_only)) return;
    short h[LS_POWER_HISTORY];
    const int n = ls_power_history(h, LS_POWER_HISTORY);
    if (!n) {
        wrap(sf, r, r.x, gy, r.w, gh + 1, ls_tr("CURRENT DRAW  one sample a minute, from the gauge"), LS_ATTR_DIM);
        return;
    }
    int peak = 1;
    for (int i = 0; i < n; i++) { const int a = h[i] < 0 ? -h[i] : h[i]; if (a > peak) peak = a; }
    const int scale = (peak + 99) / 100 * 100;
    art_ground(sf, tui_rect_intersect(r, tui_rect_make(r.x, gy, r.w, gh + 1)));
    snprintf(v, sizeof(v), ls_tr("CURRENT  %d min  top %d mA"), n, scale);
    tui_put_str(sf, r, r.x, gy, v, ls_dui_desk() ? TUI_ATTR(HUE_HI(hue), TUI_BLACK) : ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    const int cols = r.w < n / 2 + 1 ? r.w : (n + 1) / 2;
    const int first = n - cols * 2 < 0 ? 0 : n - cols * 2;
    const int levels = gh * 4;
    for (int c = 0; c < cols; c++) {
        int lv[2];
        for (int half = 0; half < 2; half++) {
            const int i = first + c * 2 + half;
            const int a = i < n ? (h[i] < 0 ? -h[i] : h[i]) : 0;
            lv[half] = i < n ? (a * levels + scale / 2) / scale : 0;
        }
        for (int row = 0; row < gh; row++) {
            const int base = row * 4;
            uint8_t bits = 0;
            for (int half = 0; half < 2; half++) {
                int k = lv[half] - base;
                if (k > 4) k = 4;
                if (k > 0) bits |= ls_braille_column((unsigned)k, half);
            }
            if (bits) ls_braille_put(sf, r, r.x + c, gy + gh - row, (int16_t)(0x2800 | bits),
                                     art_ink(TUI_ATTR(row >= gh * 3 / 4 ? (TUI_YELLOW | TUI_BRIGHT) : HUE_HI(hue), TUI_BLACK)));
        }
    }
}

static void panel_radio(tui_surface *sf, tui_rect r, uint8_t hue)
{
    char v[64];
    /* every radio plugged in or built in, and the app that has it now */
    EXT_RAM_BSS_ATTR static ls_radio_endpoint_info_t in;
    int y = r.y;
    const int n = (int)ls_radio_endpoint_count();
    for (int i = 0; i < n && y < r.y + r.h; i++) {
        if (ls_radio_endpoint_info((size_t)i, &in) != LS_RADIO_OK || !in.present) continue;
        const char *app = NULL;
        const bool busy = in.leased && in.owner[0];
        if (!busy) snprintf(v, sizeof(v), "%s", ls_tr(in.standby ? "standby" : "free"));
        else snprintf(v, sizeof(v), "%s", ls_radios_who(in.owner, &app) && app ? app : in.owner);
        const int len = (int)strlen(v);
        tui_put_str(sf, tui_rect_make(r.x, y, r.w - len - 1, 1), r.x, y, in.name, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
        tui_put_str(sf, r, r.x + r.w - len, y++, v, busy ? ls_ink_hue(TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_DIM);
    }
    if (y == r.y) tui_put_str(sf, r, r.x, y, ls_tr("no radio answers"), LS_ATTR_DIM);
}

static void panel_network(tui_surface *sf, tui_rect r, uint8_t hue)
{
    char v[64];
    int y = r.y;
    wifi_show(v, sizeof(v));
    kv(sf, r, r.x, y++, ls_tr("WI-FI"), v, hue);
    ls_val_t val;
    const bool pass = ls_value_read("wifi.ap_pass", &val, NULL) && val.kind == LS_VAL_TEXT && val.s;
    if (pass) {                                  /* name and password apart, so both can be read off */
        ls_val_t on;
        const bool up = ls_value_read("wifi.ap_on", &on, NULL) && on.i;
        kv(sf, r, r.x, y++, ls_tr("HOTSPOT"), ls_tr(up ? "on" : "off"), hue);
        snprintf(v, sizeof(v), "%s", val.s);
        kv(sf, r, r.x, y++, ls_tr("PASSWORD"), v, hue);
    }
    if (ls_value_read("ota.running", &val, NULL) && val.kind == LS_VAL_TEXT && val.s) { snprintf(v, sizeof(v), "%s", val.s); kv(sf, r, r.x, y++, ls_tr("FIRMWARE"), v, hue); }
    update_show(v, sizeof(v));
    kv(sf, r, r.x, y++, ls_tr("UPDATE"), v, hue);
}

/* One pool of memory: how full, and what is left. */
static void mem_line(tui_surface *sf, tui_rect r, int y, const char *name, uint32_t caps, unsigned low, uint8_t hue)
{
    const unsigned all = (unsigned)(heap_caps_get_total_size(caps) / 1024), left = (unsigned)(heap_caps_get_free_size(caps) / 1024);
    /* internal RAM is the scarce one: amber under 24 KB, red under 12 */
    const uint8_t c = left < low / 2 ? (TUI_RED | TUI_BRIGHT) : left < low ? (TUI_YELLOW | TUI_BRIGHT) : HUE_HI(hue);
    char v[24];
    snprintf(v, sizeof(v), "%u KB %s", left, ls_tr("free"));
    const int w = r.w - 9 - (int)strlen(v) - 1;
    tui_put_str(sf, r, r.x, y, name, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    if (w >= 8 && all) ls_meter_ascii(sf, r, r.x + 9, y, w, 1.0f - (float)left / (float)all, c);
    tui_put_str(sf, r, r.x + r.w - (int)strlen(v), y, v, ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
}

/* The clock as Clock and Time zone make it, and how the board is doing. */
static void panel_system(tui_surface *sf, tui_rect r, uint8_t hue)
{
    char v[48];
    int y = r.y;
    struct tm tm;
    const time_t now = time(NULL);
    const bool set = now > 1600000000 && ls_tz_local(now, &tm);
    if (r.h >= 7) {
        if (set) {
            ls_tz_clock_text(v, sizeof(v), tm.tm_hour, tm.tm_min, ls_tz_24h());
            const int n = (int)strlen(v);
            const bool half = n && (v[n - 1] == 'p' || v[n - 1] == 'a');
            const char ap[3] = { half && v[n - 1] == 'p' ? 'P' : 'A', 'M', 0 };
            if (half) v[n - 1] = 0;
            const int x = ls_calls_big_text(sf, r, r.x, y, v, ls_ink_hue(TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
            if (half) tui_put_str(sf, r, x + 1, y, ap, ls_ink_hue(TUI_ATTR(TUI_YELLOW, TUI_BLACK)));
            static const char DAY[7][4] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
            snprintf(v, sizeof(v), "%s %04d-%02d-%02d", ls_tr(DAY[tm.tm_wday % 7]), tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
            tui_put_str(sf, r, x + 1, y + 2, v, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        } else ls_calls_big_text(sf, r, r.x, y, "--:--", LS_ATTR_DIM);
        y += LS_CALLS_BIG_ROWS + 1;
    }
    kv(sf, r, r.x, y++, ls_tr("ZONE"), ls_tz_current_label(), hue);
    const unsigned up = (unsigned)(esp_timer_get_time() / 1000000);
    snprintf(v, sizeof(v), "%uh %02um %02us", up / 3600, up / 60 % 60, up % 60);
    kv(sf, r, r.x, y++, ls_tr("UP"), v, hue);
    if (y < r.y + r.h) mem_line(sf, r, y++, "RAM", MALLOC_CAP_INTERNAL, 24, hue);
    if (y < r.y + r.h) mem_line(sf, r, y++, "PSRAM", MALLOC_CAP_SPIRAM, 1024, hue);
}

/* ---- the first page -------------------------------------------------------- */

/* The board's own state, on one line over everything. */
static void status_line(tui_surface *sf, tui_rect r, int y)
{
    ls_gauge_t g;
    char v[64];
    int x = r.x + 1;
    if (ls_gauge_get(&g) && g.present) {
        const uint8_t c = g.percent > 50 ? (TUI_GREEN | TUI_BRIGHT) : g.percent > 20 ? (TUI_YELLOW | TUI_BRIGHT) : (TUI_RED | TUI_BRIGHT);
        if (g.full) snprintf(v, sizeof(v), "%s", ls_tr("ON USB, FULL"));
        else if (g.plugged && !g.charging && g.percent >= 100) snprintf(v, sizeof(v), "%s", ls_tr("ON USB"));
        else snprintf(v, sizeof(v), "%s %u%%", ls_tr(g.charging ? "CHARGING" : g.plugged ? "ON USB" : "BATTERY"),
                      (unsigned)g.percent);
        tui_put_str(sf, r, x, y, v, ls_ink_hue(TUI_ATTR(c, TUI_BLACK)));
        x += (int)strlen(v) + 2;
        if (g.volts_only) snprintf(v, sizeof(v), "%d.%02d V", g.millivolts / 1000, g.millivolts / 10 % 100);
        else snprintf(v, sizeof(v), "%+d mA", g.milliamps);
        tui_put_str(sf, r, x, y, v, LS_ATTR_DIM);
        x += (int)strlen(v) + 2;
    }
    snprintf(v, sizeof(v), "%s %s", ls_tr("POWER"), ls_tr(ls_power_mode_name(ls_power_mode())));
    tui_put_str(sf, r, x, y, v, ls_ink_hue(TUI_ATTR(ls_power_mode() == LS_PWR_FULL ? TUI_WHITE : (TUI_GREEN | TUI_BRIGHT), TUI_BLACK)));
}

/* A value in the width a card has: a word or two that say the same. */
static void short_value(const item_t *it, char *v, size_t n, int room)
{
    static const char *const OTA[] = { "not checked", "joining", "checking", "latest", "NEW ready", "loading", "verifying", "restarting", "failed", "updated", "asks first", "saving app" };
    static const char *const W[][2] = { { "not in this build", "--" }, { "EVERYTHING", "all" }, { "none installed", "none" },
                                        { "who has what", "in use" }, { "header pins", "header" }, { "not joined", "none" },
                                        { "radio key", "radio" }, { "none, set one", "none" }, { "lock now", "lock" }, { "sound on", "on" } };
    ls_val_t o;
    if (it->show == update_show && ls_value_read("ota.stage", &o, NULL) && o.kind == LS_VAL_INT && o.i >= 0 && o.i < (long)(sizeof(OTA) / sizeof(OTA[0]))) {
        snprintf(v, n, "%s", ls_tr(OTA[o.i]));
        return;
    }
    if (it->show == ap_show) {               /* its name alone here, never part of a password */
        char *gap = strstr(v, "  "), *end;
        if (gap) *gap = 0;
        if ((int)strlen(v) > room && (end = strrchr(v, '-')) && end[1]) memmove(v, end + 1, strlen(end + 1) + 1);
    }
    unsigned a, b;
    if (it->show == packs_show && (int)strlen(v) > room) {
        if (sscanf(v, "ready: %u", &a) == 1) snprintf(v, n, ls_tr("%u here"), a);
        else if (sscanf(v, "fetching %u of %u", &a, &b) == 2) snprintf(v, n, ls_tr("%u of %u"), a, b);
    }
    if ((int)strlen(v) <= room) return;
    for (unsigned i = 0; i < sizeof(W) / sizeof(W[0]); i++) if (!strcmp(v, ls_tr(W[i][0]))) { snprintf(v, n, "%s", ls_tr(W[i][1])); return; }
    char *c = strstr(v, " after");           /* the first part says it: "1 min", "none" */
    if (!c) c = strstr(v, ", ");
    if (!c) c = strstr(v, " / ");
    if (c) *c = 0;
    if (!strncmp(v, "AUTO: ", 6) && (int)strlen(v) > room) memmove(v, v + 6, strlen(v + 6) + 1);
}

/* A card: its page's name, art where there is room for it, and every setting
   on the page as it stands. `art` is the rows the picture has. A tap on a line opens the page on that line. */
static void card_draw(tui_surface *sf, tui_rect a, int p, bool sel, int art)
{
    const set_page_t *pg = &SET_PAGES[p];
    const uint8_t hue = pg->hue, name = ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK));
    ls_panel_box(sf, a, NULL, sel ? HUE_HI(hue) : hue);
    char t[24];
    snprintf(t, sizeof(t), " %s ", ls_tr(pg->title));
    tui_put_str(sf, a, a.x + 1, a.y, t, ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, HUE_HI(hue))));
    tui_put_char(sf, a, a.x + a.w - 2, a.y, '>', name);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (sel) ls_fill_dither(sf, in, LS_DITHER_LIGHT, hue);
    int y = in.y;
    if (art) { ls_icon_draw(sf, in, in.x + (in.w - LS_ICON_COLS) / 2, y + (art - LS_ICON_ROWS) / 2, pg->icon, name); y += art; }
    for (int i = 0, k = 0; i < pg->n && y < in.y + in.h; i++) {
        const item_t *it = &pg->items[i];
        if (!shown(it)) continue;
        char v[64];
        it->show(v, sizeof(v));
        tui_rect ln = tui_rect_make(in.x, y, in.w, 1), hole;
        const char *label = ls_tr(it->label);
        if (ls_tui_cutout(&hole) && y >= hole.y && y < hole.y + hole.h &&
            hole.x > in.x && hole.x < in.x + in.w) {
            ln.w = hole.x - in.x;
            if (it->show == loraport_show) label = ls_tr("LoRa");
            if (it->show == loramod_show) label = ls_tr("Module");
        }
        tui_put_str(sf, ln, in.x + ((int)strlen(label) < ln.w), y, label, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
        int room = ln.w - (int)strlen(label) - 3, n = (int)strlen(v);
        uint8_t va = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
        if (it->on) {
            /* a switch is on or off here, whatever it calls it on its page */
            const bool on = it->on() != 0;
            snprintf(v, sizeof(v), "%s", ls_tr(on ? "on" : "off"));
            n = (int)strlen(v);
            va = on ? ls_ink_hue(TUI_ATTR(it->warn ? TUI_RED | TUI_BRIGHT : TUI_GREEN | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_FAINT;
        }
        /* A value cut by the card says so: a hotspot password one letter
           short read as the whole password. */
        if (!it->on) { short_value(it, v, sizeof(v), room); n = (int)strlen(v); }
        if (n > room && room < 10) room = 0;          /* half a short word says nothing: the page has it */
        if (n > room && room > 3) { v[room - 2] = v[room - 1] = '.'; v[room] = 0; n = room; }
        if (room > 3) tui_put_str(sf, ln, in.x + ln.w - 1 - n, y, v, va);
        hit_add(ln, k++, p);
        y++;
    }
}
static int card_rows(int p)
{
    int n = 2;
    for (int i = 0; i < SET_PAGES[p].n; i++) n += shown(&SET_PAGES[p].items[i]);
    return n;
}

/* The way into the list of everything. */
static void find_key(tui_surface *sf, tui_rect a, const char *words, bool sel)
{
    const uint8_t hue = TUI_YELLOW;
    ls_panel_box(sf, a, NULL, sel ? HUE_HI(hue) : hue);
    const tui_rect f = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    ls_fill_dither(sf, f, sel ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);
    tui_put_str(sf, f, f.x + 1, f.y, " (_)= ", ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
    char t[48];
    snprintf(t, sizeof(t), " %s ", words ? words : "");
    if (words) tui_put_str(sf, f, f.x + 7, f.y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    s_findkey = a;
}

/* The cards by column, each as tall as what it holds, the next one always in
   the column with the most room; a column's spare rows go to art. False when
   they do not all fit. */
static bool cards_flow(tui_surface *sf, tui_rect area, int cols)
{
    int8_t col[SETP_COUNT];
    int used[3] = {0};
    for (int c = 0; c < N_CARDS; c++) {
        int to = 0;
        for (int i = 1; i < cols; i++) if (used[i] < used[to]) to = i;
        col[c] = (int8_t)to;
        used[to] += card_rows(c + 1);
        if (used[to] > area.h) return false;
    }
    /* what a column has over goes to its pictures, first come; the rest of
       it is air around them, so no card ends in an empty frame */
    int8_t art[SETP_COUNT] = {0};
    for (int i = 0; i < cols; i++) {
        int n = 0;
        for (int c = 0; c < N_CARDS; c++) {
            if (col[c] != i) continue;
            if (area.h - used[i] >= LS_ICON_ROWS) { art[c] = LS_ICON_ROWS; used[i] += LS_ICON_ROWS; n++; }
        }
        for (int c = 0, k = 0, over = area.h - used[i]; n && c < N_CARDS; c++)
            if (col[c] == i && art[c]) { const int e = over / n + (k++ < over % n); if (art[c] + e <= 2 * LS_ICON_ROWS) art[c] = (int8_t)(art[c] + e); }
    }
    int y[3] = { area.y, area.y, area.y };
    for (int c = 0; c < N_CARDS; c++) {
        const int i = col[c], x = area.x + area.w * i / cols;
        const int h = card_rows(c + 1) + art[c];
        const tui_rect a = tui_rect_make(x, y[i], area.x + area.w * (i + 1) / cols - x, h);
        card_draw(sf, a, c + 1, s_sel == s_vis_n + c, art[c]);
        hit_add(a, 0, c + 1);
        y[i] += h;
    }
    return true;
}

static void draw_root(tui_surface *sf, tui_rect body)
{
    const bool wide = ls_tui_is_wide() && body.w >= 70, small = !wide && body.h < 40;
    tui_rect left = body, area = body;
    if (wide) {
        left.w = body.w * 2 / 5 > 44 ? 44 : body.w * 2 / 5;
        if (body.h < 8 + 2 * ls_level_pitch(3) && body.w >= 74) left.w = 38;     /* one long slider */
        area = tui_rect_make(body.x + left.w + 1, body.y, body.w - left.w - 1, body.h);
    }
    status_line(sf, left, left.y);
    /* the line is a way into POWER as well as a reading */
    hit_add(tui_rect_make(left.x, left.y, left.w, 1), 0, SETP_POWER);
    int y = left.y + 1;
    find_key(sf, tui_rect_make(left.x, y, left.w, 3), ls_tr("FIND A SETTING"), s_sel == E_FIND);
    y += 3;
    /* volume and brightness as the radio screens' slider cards (volume in
       SOUND's colour, brightness in DISPLAY's), then mute, lock and rotate */
    const int least = ls_level_pitch(3), most = wide ? 10 : least > 7 ? least : 7;
    const int room = left.y + left.h - y - (wide ? 4 : small ? 4 + 2 * N_CARDS : 4);
    /* Over each other where that leaves the menus their rows, else their two
       names over one large slider: a tap on a name gives it the slider. */
    const bool desk = ls_tui_compact(), over = desk || room >= 2 * least;
    int sh = over ? room / 2 : room;
    if (sh > most) sh = most;
    if (small && sh > least) sh = least;
    if (sh < 4) sh = 4;
    if (!over) {
        ls_radio_card_t c[2];
        char v[2][8];
        for (int i = 0; i < 2; i++) {
            snprintf(v[i], sizeof(v[i]), "%d%%", QUICK_ITEMS[i].pct());
            c[i] = (ls_radio_card_t){ .label = QUICK_ITEMS[i].label, .value = v[i], .frac = QUICK_ITEMS[i].pct() / 100.0f,
                                      .hue = i ? TUI_CYAN : TUI_MAGENTA, .live = true, .settable = true };
        }
        if (s_sel < 2) s_two.sel = (int8_t)s_sel;
        const int th = room > 9 ? 9 : room < 8 ? 8 : room;
        ls_levels_draw(&s_two, sf, tui_rect_make(left.x, y, left.w, th), c, 2);
        for (int i = 0; i < 2; i++) {
            s_lvl[i].down = c[i].down; s_lvl[i].up = c[i].up; s_lvl[i].bar = c[i].bar;
            s_lv[i] = c[i].bar.h > 0 ? tui_rect_make(left.x, c[i].bar.y, left.w, c[i].bar.h) : tui_rect_make(0, 0, 0, 0);
            if (s_lv[i].w) hit_add(s_lv[i], i, -1);
        }
        y += th;
    } else for (int i = 0; i < 2; i++) {
        const uint8_t hue = i ? TUI_CYAN : TUI_MAGENTA;
        const tui_rect a = tui_rect_make(left.x, y, left.w, sh);
        if (desk) row_draw(sf, tui_rect_make(a.x, a.y, a.w, 3), i, hue, s_sel == i);
        else lv_draw(sf, a, &QUICK_ITEMS[i], i, hue);
        hit_add(a, i, -1);
        y += desk ? 3 : a.h;
    }
    const int cw = left.w / 3, lh = wide && left.y + left.h - y >= 4 ? 4 : 3;
    for (int k = 0; k < 3; k++) {
        const tui_rect a = tui_rect_make(left.x + k * cw, y, k == 2 ? left.w - 2 * cw : cw, lh);
        row_draw(sf, a, k + 2, TUI_CYAN, s_sel == k + 2);
        hit_add(a, k + 2, -1);
    }
    y += lh;
    if (!wide) area = tui_rect_make(body.x, y, body.w, body.y + body.h - y);
    if (area.h < 3) return;
    if (cards_flow(sf, area, wide && area.w >= 66 ? 3 : 2)) return;
    /* not room for everything: each card its share, the first of its settings */
    const int cols = area.w >= 66 || (area.h < 9 && area.w >= 48) ? 3 : 2, rows = (N_CARDS + cols - 1) / cols;
    for (int c = 0; c < N_CARDS; c++) {
        const int row = c / cols, over = N_CARDS - row * cols, in = over < cols ? over : cols, i = c % cols;
        const int y0 = area.y + area.h * row / rows, x0 = area.x + area.w * i / in;     /* a short row fills the width */
        const tui_rect a = tui_rect_make(x0, y0, area.x + area.w * (i + 1) / in - x0, area.y + area.h * (row + 1) / rows - y0);
        card_draw(sf, a, c + 1, s_sel == s_vis_n + c, 0);
        hit_add(a, 0, c + 1);
    }
}

/* ---- a page ------------------------------------------------------------------ */

/* Words into a box, a line at a time; the lines it used. */
static int wrap(tui_surface *sf, tui_rect box, int x, int y, int w, int rows, const char *t, uint8_t at)
{
    int used = 0;
    while (*t && used < rows) {
        int n = (int)strlen(t), cut = n;
        if (n > w) { cut = w; while (cut > 0 && t[cut] != ' ') cut--; if (!cut) cut = w; }
        char line[96];
        snprintf(line, sizeof(line), "%.*s", cut < 95 ? cut : 95, t);
        tui_put_str(sf, box, x, y + used++, line, at);
        t += cut;
        while (*t == ' ') t++;
    }
    return used;
}

/* The lines a slider takes of a list with `rh` rows a line. */
#define LV_LINES(rh) ((ls_level_pitch(4) + (rh) - 1) / (rh))

/* Which line each row of the list is on: short ones pair up. */
EXT_RAM_BSS_ATTR static struct { uint8_t line, side; } s_at[MAX_VIS];      /* side 0 whole, 1 left, 2 right */
static int list_lines(int w, int rh)
{
    int n = 0;
    for (int k = 0; k < s_vis_n; k++, n++) {
        s_at[k].line = (uint8_t)n; s_at[k].side = 0;
        const item_t *a = s_vis[k].it, *b = k + 1 < s_vis_n ? s_vis[k + 1].it : NULL;
        if (!ls_tui_compact() && lv_of(a) >= 0) {       /* a slider has the width, and the rows to be clear of the next */
            n += LV_LINES(rh) - 1;
            continue;
        }
        if (!ls_tui_compact() && b && lv_of(b) >= 0) continue;
        if (w < 90 ? w < 36 || !a || !b || s_vis[k].page != s_vis[k + 1].page || !(a->on || a->half) || !(b->on || b->half)
                   : k + 1 >= s_vis_n) continue;
        s_at[k].side = 1;
        s_at[++k].line = (uint8_t)n; s_at[k].side = 2;
    }
    return n;
}

/* The rows of s_vis as boxes `rh` tall, carried by a finger when there are
   more than fit. The rows it used. */
static int list_draw(tui_surface *sf, tui_rect list, int rh)
{
    const int lines = list_lines(list.w, rh), fit = list.h / rh;
    const bool more = lines > fit;
    if (fit < 1) return 0;
    if (!s_lvl[0].drag.on && !s_lvl[1].drag.on) (void)ls_drag_scroll(&s_drag, list, rh, &s_first, lines, fit);
    if (s_follow && s_sel < s_vis_n) {
        const int at = s_at[s_sel].line, end = at + (!ls_tui_compact() && lv_of(s_vis[s_sel].it) >= 0 ? LV_LINES(rh) : 1);
        if (end > s_first + fit) s_first = end - fit;
        if (at < s_first) s_first = at;
        s_follow = false;
    }
    if (s_first > lines - fit) s_first = lines - fit;
    if (s_first < 0) s_first = 0;
    const int w = list.w - (more ? 2 : 0);
#ifdef LSSIM_AIR
    if (s_page==SETP_SOUND && getenv("LSSIM_LAYOUT")) {
        int ox,oy,cw;
        ls_tui_geometry(NULL,NULL,&cw,NULL);
        ls_tui_inset(&ox,&oy);
        printf("layout-pane %d,%d\n",ox+list.x*cw,ox+(list.x+w)*cw);
    }
#endif
    for (int k = 0; k < s_vis_n; k++) {
        const int at = s_at[k].line - s_first, half = w / 2;
        int tall = !ls_tui_compact() && lv_of(s_vis[k].it) >= 0 ? LV_LINES(rh) : 1;
        if (tall > fit) tall = fit;
        if (at < 0 || at + tall > fit) continue;
        const tui_rect a = tui_rect_make(list.x + (s_at[k].side == 2 ? half : 0), list.y + at * rh,
                                         s_at[k].side == 0 ? w : s_at[k].side == 1 ? half : w - half, rh * tall);
        /* A bottom picker owns the lower half. Don't leave a slice of
           the next setting between a complete row and the grip. */
        if (s_page == SETP_SOUND && ls_picker_active() && a.y + a.h > sf->h/2 + 1) continue;
        row_draw(sf, a, k, s_vis[k].it ? SET_PAGES[s_vis[k].page].hue : TUI_WHITE, s_sel == k);
        hit_add(a, k, -1);
    }
    if (more) {                                 /* how far down the list this is */
        const int h = fit * rh, x = list.x + list.w - 1;
        for (int i = 0; i < h; i++) {
            const bool on = i * lines >= s_first * h && i * lines < (s_first + fit) * h;
            tui_put_char(sf, list, x, list.y + i, on ? '#' : ':', on ? ls_ink_hue(TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_FAINT);
        }
    }
    return (lines < fit ? lines : fit) * rh;
}

/* BACK at the left of `r`; what is left of it. */
static tui_rect back_draw(tui_surface *sf, tui_rect r, uint8_t hue)
{
    s_back = tui_rect_make(r.x, r.y, 12, 3);
    ls_panel_box(sf, s_back, NULL, HUE_HI(hue));
    tui_fill(sf, tui_rect_make(s_back.x + 1, s_back.y + 1, s_back.w - 2, 1), ' ', ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, HUE_HI(hue))));
    tui_put_str(sf, s_back, s_back.x + 2, s_back.y + 1, ls_tr("< BACK"), ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, HUE_HI(hue))));
    return tui_rect_make(r.x + 13, r.y, r.w - 13, 3);
}

/* The other pages, one press away: with their art where there is room. */
static void pages_draw(tui_surface *sf, tui_rect r)
{
    const int n = N_CARDS - (s_page > 0), rows = (n + 2) / 3;
    if (r.h < rows * 3) return;
    const bool two = r.h >= rows * 3;
    const int show = two ? rows : 1, cols = two ? 3 : n;
    int h = r.h / show;
    if (h > LS_ICON_ROWS + 6) h = LS_ICON_ROWS + 6;
    for (int c = 0, i = 0; c < N_CARDS; c++) {
        if (c + 1 == s_page) continue;
        const set_page_t *cp = &SET_PAGES[c + 1];
        const int row = i / cols, in = row == show - 1 && n - row * cols < cols ? n - row * cols : cols, k = i % cols, x = r.w * k / in;
        const tui_rect a = tui_rect_make(r.x + x, r.y + row * h, r.w * (k + 1) / in - x, h);
        const uint8_t lit = ls_ink_hue(TUI_ATTR(HUE_HI(cp->hue), TUI_BLACK));
        ls_panel_box(sf, a, NULL, cp->hue);
        const char *t = ls_tr(cp->title);
        const int tw = (int)strlen(t);
        if (h >= LS_ICON_ROWS + 2 && a.w >= LS_ICON_COLS + 2) {
            char cap[24];
            snprintf(cap, sizeof(cap), " %s ", t);
            tui_put_str(sf, a, a.x + 1, a.y, cap, ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, cp->hue)));
            ls_icon_draw(sf, a, a.x + (a.w - LS_ICON_COLS) / 2, a.y + (h - LS_ICON_ROWS) / 2, cp->icon, lit);
        } else {
            const tui_rect f = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
            ls_fill_dither(sf, f, LS_DITHER_LIGHT, cp->hue);
            tui_put_str(sf, f, f.x + (f.w > tw ? (f.w - tw) / 2 : 0), f.y + (f.h - 1) / 2, t, lit);
        }
        hit_add(a, 0, c + 1);
        i++;
    }
}

/* FIND: what is typed, and every setting it leaves, changed right here. */
static void draw_find(tui_surface *sf, tui_rect body)
{
    const tui_rect top = back_draw(sf, body, TUI_YELLOW);
    char t[32];
    snprintf(t, sizeof(t), "%s_", s_find);
    find_key(sf, top, s_find[0] || s_typing || ls_tui_keys_shown() ? t : ls_tr("type a word"), s_typing);
    snprintf(t, sizeof(t), " %d ", s_vis_n);
    tui_put_str(sf, top, top.x + top.w - (int)strlen(t) - 2, top.y, t, ls_ink_hue(TUI_ATTR(s_vis_n ? TUI_GREEN | TUI_BRIGHT : TUI_RED | TUI_BRIGHT, TUI_BLACK)));
    tui_rect list = tui_rect_make(body.x, body.y + 3, body.w, body.h - 3);
    int rh = 5, lines = list_lines(list.w, rh);
    while (rh > 3 && lines * rh > list.h) lines = list_lines(list.w, --rh);
    const int over = list.h - lines * rh, nav = over >= 25 ? 24 : over >= 10 ? 9 : 0;
    pages_draw(sf, tui_rect_make(list.x, list.y + list.h - nav, list.w, nav));
    list.h -= nav;
    list_draw(sf, list, rh);
}

static void draw_page(tui_surface *sf, tui_rect body, const set_page_t *pg)
{
    const uint8_t hue = pg->hue;
    const bool wide = ls_tui_is_wide() && body.w >= 70;
    tui_rect head = body, list = body;
    if (wide) {
        head.w = body.w * 2 / 5 > 46 ? 46 : body.w * 2 / 5;
        /* A full card name and its volume share the line with the icon.
           Keep the same head width on camera glass in both rotations. */
        if (s_page == SETP_SOUND && body.w >= 100) head.w = 46;
        list = tui_rect_make(body.x + head.w + 1, body.y, body.w - head.w - 1, body.h);
        tui_rect hole;
        if (s_page == SETP_SOUND && ls_tui_cutout(&hole) && hole.x >= list.x)
            list.w = hole.x - list.x;
        if (s_page == SETP_SOUND && !(list.w & 1)) { ++head.w; ++list.x; --list.w; }
    }
    /* BACK, the page's name in its colour, and the way to everything else */
    const tui_rect top = back_draw(sf, head, hue);
    tui_put_str(sf, head, top.x + 1, head.y + 1, ls_tr(pg->title), ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
    const int fw = (int)strlen(ls_tr(pg->title)) + 2 > top.w - 14 ? 9 : 14;        /* the glass alone beside a long name */
    find_key(sf, tui_rect_make(top.x + top.w - fw, top.y, fw, 3), fw < 14 ? NULL : ls_tr("FIND"), false);
    const int lines = list_lines(list.w, 3);
    int rh, ph = pg->panel_rows;
    ls_gauge_t g;                                /* no battery: no graph to leave room for */
    if (s_page == SETP_POWER && !(ls_gauge_get(&g) && g.present)) ph = 8;
    tui_rect rest;                               /* what is left goes to the other pages */
    if (wide) {
        if (ph > head.h - 9) ph = head.h - 9;
        rh = lines ? list.h / lines : 3;
        rest = tui_rect_make(head.x, head.y + 3 + ph, head.w, head.h - 3 - ph);
    } else {
        /* tall rows when there is room; on a short screen the rows come first */
        const int avail = body.h - 3;
        for (rh = 6; rh > 3 && lines * rh + ph + 8 > avail; rh--) { }
        if (ph > avail - lines * rh) ph = avail - lines * rh;
        if (ph < 6) ph = 0;
        list = tui_rect_make(body.x, body.y + 3 + ph, body.w, avail - ph);
        const int used = lines * rh < list.h ? lines * rh : list.h, over = list.h - used;
        const int nav = over >= 19 ? (over - 3 > 24 ? 24 : over - 3) / 2 * 2 : over >= 9 ? 6 : 0;
        rest = tui_rect_make(body.x, body.y + body.h - nav, body.w, nav);
        list.h -= nav;
    }
    if (rh > 6) rh = 6;
    if (s_page == SETP_SOUND && !wide && lines && list.h >= 7*lines) rh = 7;
    if (rh < 3) rh = 3;
    if (s_page != SETP_SOUND || !wide || !ls_picker_active()) pages_draw(sf, rest);
    /* the live panel: the page's art and what its settings act on */
    const tui_rect pb = tui_rect_make(head.x, head.y + 3, head.w, ph);
    if (pb.h >= 4) {
        ls_panel_box(sf, pb, NULL, hue);
        const tui_rect in = tui_rect_make(pb.x + 1, pb.y + 1, pb.w - 2, pb.h - 2);
        int px = in.x + 1;
        if (in.h >= LS_ICON_ROWS && in.w >= LS_ICON_COLS + 24) {
            ls_icon_draw(sf, in, in.x + 1, in.y, pg->icon, ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
            px = in.x + LS_ICON_COLS + 3;
        }
        if (pg->panel) pg->panel(sf, tui_rect_make(px, in.y, in.x + in.w - px, in.h), hue);
    }
    const int used = list_draw(sf, list, rh);
    /* what the selected row does, under the rows when there is room */
    if (list.h - used >= 3 && s_sel < s_vis_n && s_vis[s_sel].it) {
        const char *label = s_vis[s_sel].it->label;
        if (help_for(label)[0] == '~') return;
        tui_put_str(sf, list, list.x + 1, list.y + used + 1, ls_tr(label), ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK)));
        wrap(sf, list, list.x + 1, list.y + used + 2, list.w - 2, list.h - used - 2, ls_tr(help_for(label)), LS_ATTR_DIM);
    }
}

/* THE SQUARE FORM. The first page is nine cards a thumb wide: the pages by
   their art with the setting that matters most as it stands, FIND, and the
   bug report. A page is its live panel over the settings, sideways to the
   next one, a finger up and down through a long one. */
#define HIT_REPORT 99
static void sq_value(int page, char *a, size_t n)
{
    a[0] = 0;
    switch (page) {
    case SETP_DISPLAY: snprintf(a, n, "light %d%%", display_ctl_get_user()); break;
    case SETP_SOUND:   if (audio_is_muted()) snprintf(a, n, "muted"); else snprintf(a, n, "vol %d%%", audio_volume_get()); break;
    case SETP_POWER: {
        ls_gauge_t g;
        if (ls_gauge_get(&g) && g.present) snprintf(a, n, g.plugged ? "USB  %u%%" : "battery %u%%", (unsigned)g.percent);
        else snprintf(a, n, "%s", ls_tr(ls_power_mode_name(ls_power_mode())));
        break;
    }
    case SETP_RADIO:
#if LS_TV_RX_USB
        if (ls_w16_present()) { snprintf(a, n, "W16"); break; }
#endif
        if (ls_lora_present()) loramod_show(a, n); else snprintf(a, n, "no LoRa");
        break;
    case SETP_NETWORK: if (sq_no_wifi_module()) snprintf(a, n, "no Wi-Fi"); else wifi_show(a, n); break;
    case SETP_SYSTEM:  snprintf(a, n, "RAM %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024)); break;
#if LS_HAS_SLIDES
    case SETP_SCROLL:  snprintf(a, n, "%s", ls_tr(swpage_on() ? "with finger" : "by page")); break;
#endif
    default: break;
    }
}

static void sq_card(tui_surface *sf, tui_rect a, const char *title, int icon, const char *value, uint8_t hue, bool sel)
{
    const uint8_t hi = ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK));
    ls_rframe(sf, a, a, sel ? '=' : '-', hi);
    const int over = a.h - 2 - LS_ICON_ROWS;
    ls_icon_draw(sf, a, a.x + (a.w - LS_ICON_COLS) / 2, a.y + 1 + (over > 0 ? over / 2 : 0), icon, hi);
    char t[32];
    snprintf(t, sizeof(t), " %s ", title);
    tui_put_str(sf, a, a.x + (a.w - (int)strlen(t)) / 2, a.y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (!value[0]) return;
    snprintf(t, sizeof(t), " %.*s ", a.w - 4 < 28 ? a.w - 4 : 28, value);
    tui_put_str(sf, a, a.x + (a.w - (int)strlen(t)) / 2, a.y + a.h - 1, t, hi);
}

static void draw_square(tui_surface *sf, tui_rect a, const set_page_t *pg)
{
    if (s_page == SETP_FIND) { draw_find(sf, a); return; }
    if (s_page == SETP_ROOT) {
        status_line(sf, a, a.y);
        hit_add(tui_rect_make(a.x, a.y, a.w, 1), 0, SETP_POWER);
        const bool keys = ls_tui_keys_shown();
        for (int c = 0; c < 9; c++) {
            const int x0 = a.w * (c % 3) / 3, x1 = a.w * (c % 3 + 1) / 3;
            const int y0 = (a.h - 1) * (c / 3) / 3, y1 = (a.h - 1) * (c / 3 + 1) / 3;
            const tui_rect r = tui_rect_make(a.x + x0, a.y + 1 + y0, x1 - x0, y1 - y0);
            char v[64];
            if (c < N_CARDS && c < 7) {
                const set_page_t *cp = &SET_PAGES[c + 1];
                sq_value(c + 1, v, sizeof(v));
                sq_card(sf, r, ls_tr(cp->title), cp->icon, v, cp->hue, keys && s_sel == s_vis_n + c);
                hit_add(r, 0, c + 1);
            } else if (c == 7) {
                sq_card(sf, r, ls_tr("FIND"), LS_ICON_EXPERIMENT, ls_tr("by name"), TUI_YELLOW, keys && s_sel == E_FIND);
                s_findkey = r;
            } else if (c == 8) {
                snprintf(v, sizeof(v), "%s", ls_report_offer_pending() ? "restart" : "send");
                sq_card(sf, r, ls_tr("REPORT"), LS_ICON_BOOTLOG, v, TUI_RED, false);
                hit_add(r, 0, HIT_REPORT);
            }
        }
        return;
    }
    const uint8_t hue = pg->hue, hi = ls_ink_hue(TUI_ATTR(HUE_HI(hue), TUI_BLACK));
    char v[24];
    const char *name = ls_tr(pg->title);
    tui_put_str(sf, a, a.x + 1, a.y, name, hi);
    snprintf(v, sizeof(v), "%d / %d", s_page, N_CARDS);
    const int vx = a.x + a.w - 1 - (int)strlen(v);
    for (int c = a.x + 2 + (int)strlen(name); c < vx - 1; c++) ls_box_put(sf, a, c, a.y, LS_BOX_H, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    tui_put_str(sf, a, vx, a.y, v, hi);
    const int lines = list_lines(a.w, 3);
    int y = a.y + 1, left = a.h - 1 - lines * 3;
    if (left >= LS_ICON_ROWS + 2 && pg->panel) {
        int ph = left;
        if (ph > pg->panel_rows + 2) ph = pg->panel_rows + 2;
        if (s_page == SETP_SOUND && left >= lines + 7) ph = 7;
        const tui_rect pb = tui_rect_make(a.x, y, a.w, ph);
        ls_panel_box(sf, pb, NULL, hue);
        ls_icon_draw(sf, pb, pb.x + 2, y + (ph - LS_ICON_ROWS) / 2, pg->icon, hi);
        const int px = pb.x + LS_ICON_COLS + 4;
        pg->panel(sf, tui_rect_make(px, y + 1, pb.x + pb.w - 1 - px, ph - 2), hue);
        y += ph;
        left -= ph;
    }
    list_draw(sf, tui_rect_make(a.x, y, a.w, a.y + a.h - y), lines && left >= lines ? 4 : 3);
}

/* THE DESK FORM: a property list, one row a setting or a page. */
static void draw_compact(tui_surface *sf, tui_rect body, const set_page_t *pg)
{
    int w = body.w > 76 ? 76 : body.w;
    const int x = body.x + 1;
    tui_put_str(sf, body, x + 1, body.y, ls_tr("SETTING"), ls_ink_hue(TUI_ATTR(pg->hue, TUI_BLACK)));
    tui_put_str(sf, body, x + 23, body.y, ls_tr("VALUE"), ls_ink_hue(TUI_ATTR(pg->hue, TUI_BLACK)));
    for (int c = 0; c < w - 2; c++)
        ls_box_put(sf, body, x + c, body.y + 1, LS_BOX_H, TUI_ATTR(LS_FAINT_FG, TUI_BLACK));
    int y = body.y + 2;
    if (s_page != SETP_ROOT) {
        s_back = tui_rect_make(x, y, w - 2, 1);
        tui_put_str(sf, body, x + 1, y++, ls_tr("< SETTINGS"), ls_ink_hue(TUI_ATTR(HUE_HI(pg->hue), TUI_BLACK)));
        if (s_page == SETP_FIND) tui_put_str(sf, body, x + 23, y - 1, s_find, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
    for (int k = s_page == SETP_ROOT ? 0 : lines_first(body.y + body.h - y); k < s_vis_n && y < body.y + body.h; k++, y++) {
        const tui_rect row = tui_rect_make(x, y, w - 2, 1);
        line_draw(sf, row, k, pg->hue, s_sel == k);
        hit_add(row, k, -1);
    }
    if (s_page == SETP_ROOT)
        for (int c = 0; c < N_CARDS && y < body.y + body.h; c++, y++) {
            const set_page_t *cp = &SET_PAGES[c + 1];
            const tui_rect row = tui_rect_make(x, y, w - 2, 1);
            const bool sel = s_sel == s_vis_n + c;
            /* In a desk window the chosen row is the scheme's selection, words and all. */
            const uint8_t bar = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE, TUI_BLUE));
            const bool own = !ls_ink_on || !sel;
            if (sel) tui_fill(sf, row, ' ', bar);
            tui_put_str(sf, row, row.x + 1, y, ls_tr(cp->title), own ? TUI_ATTR(HUE_HI(cp->hue), sel ? TUI_BLUE : TUI_BLACK) : bar);
            /* the line stops short of the arrow, not under it */
            tui_put_str(sf, tui_rect_make(row.x, y, row.w - 3, 1), row.x + 19, y, ls_tr(cp->what), own ? TUI_ATTR(TUI_WHITE, sel ? TUI_BLUE : TUI_BLACK) : bar);
            tui_put_char(sf, row, row.x + row.w - 2, y, '>', own ? TUI_ATTR(HUE_HI(cp->hue), sel ? TUI_BLUE : TUI_BLACK) : bar);
            hit_add(row, 0, c + 1);
        }
    if (body.w >= w + 28 && s_page != SETP_ROOT && pg->panel && body.h >= 9) {
        const tui_rect side = tui_rect_make(body.x + w + 1, body.y, body.w - w - 1, 8);
        tui_box(sf, side, ls_tr(pg->title), ls_ink_hue(TUI_ATTR(pg->hue, TUI_BLACK)));
        pg->panel(sf, tui_rect_make(side.x + 2, side.y + 1, side.w - 4, side.h - 2), pg->hue);
    }
}

#if LS_TUI_HAS_COMPACT
/* A desk window: a property sheet the way Control Panel lays one out. The
   categories in a list well down the left (General is the quick settings,
   the rest the pages), the chosen one's settings in a group box holding a
   list well with a header like a list view's, the page's live panel in a
   group box under it, and what the chosen row does in the window's status
   bar. On General, Down past the last setting walks the category list. */
static void title_case(char *out, size_t n, const char *s)
{
    size_t k = 0;
    bool first = true;
    for (; s && *s && k + 1 < n; s++) {
        char c = *s;
        if (!first && c >= 'A' && c <= 'Z') c = (char)(c + 32);
        first = c == ' ';
        out[k++] = c;
    }
    out[k] = 0;
}

static void draw_desk(tui_surface *sf, tui_rect body, const set_page_t *pg)
{
    tui_fill(sf, body, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    const uint8_t head = ls_ink(LS_INK_KEY, TUI_ATTR(TUI_BLACK, TUI_WHITE));
    const uint8_t text = ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    const uint8_t bar = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE, TUI_BLUE));
    char name[32];
    body = tui_rect_make(body.x, body.y + 1, body.w, body.h - 2);       /* a cell of face above and below */

    /* The categories. */
    const int nw = body.w >= 70 ? 20 : 16;
    const tui_rect nav = ls_dui_well(sf, tui_rect_make(body.x, body.y, nw, body.h), NULL);
    tui_fill(sf, tui_rect_make(nav.x, nav.y, nav.w, 1), ' ', head);
    tui_put_str(sf, nav, nav.x + 1, nav.y, ls_tr("Category"), head);
    const int on = s_page == SETP_ROOT && s_sel >= s_vis_n && s_sel < E_FIND ? s_sel - s_vis_n + 1 : s_page;
    for (int c = 0; c <= N_CARDS && nav.y + 1 + c < nav.y + nav.h; c++) {
        const set_page_t *cp = &SET_PAGES[c];
        const tui_rect row = tui_rect_make(nav.x, nav.y + 1 + c, nav.w, 1);
        const bool sel = c == on;
        const uint8_t band = ls_dui_line(sf, row, sel, true);
        if (sel) tui_fill(sf, row, ' ', bar);
        ls_box_put(sf, row, row.x + 1, row.y, LS_SHAPE_SQUARE, band ? band : TUI_ATTR(HUE_HI(cp->hue), TUI_BLACK));
        title_case(name, sizeof(name), c ? ls_tr(cp->title) : "General");
        tui_put_str(sf, row, row.x + 3, row.y, name, band ? band : text);
        if (c) hit_add(row, 0, c);
        else if (s_page != SETP_ROOT) s_back = row;
    }

    /* The chosen page. */
    const tui_rect rr = tui_rect_make(body.x + nw + 1, body.y, body.w - nw - 1, body.h);
    const bool panel = s_page != SETP_ROOT && pg->panel && rr.h >= 18;
    const int ph = panel ? 9 : 0;
    if (s_page == SETP_FIND) snprintf(name, sizeof(name), "Find: %s_", s_find);
    else title_case(name, sizeof(name), s_page == SETP_ROOT ? "General" : ls_tr(pg->title));
    const tui_rect g = ls_dui_group(sf, tui_rect_make(rr.x, rr.y, rr.w, rr.h - ph), name);
    if (s_page != SETP_ROOT && pg->what) {
        tui_put_str(sf, g, g.x + 1, g.y, ls_tr(pg->what), ls_ink(LS_INK_DIM, LS_ATTR_DIM));
    }
    const int top = s_page != SETP_ROOT && pg->what ? 2 : 1;
    const tui_rect in = ls_dui_well(sf, tui_rect_make(g.x + 1, g.y + top, g.w - 2, g.h - top - 1), NULL);
    tui_fill(sf, tui_rect_make(in.x, in.y, in.w, 1), ' ', head);
    tui_put_str(sf, in, in.x + 1, in.y, ls_tr("Setting"), head);
    tui_put_str(sf, in, in.x + 20, in.y, ls_tr("Value"), head);
    tui_put_char(sf, in, in.x + 19, in.y, '|', head);
    int y = in.y + 1;
    for (int k = s_page == SETP_ROOT ? 0 : lines_first(in.y + in.h - y); k < s_vis_n && y < in.y + in.h; k++, y++) {
        const tui_rect row = tui_rect_make(in.x, y, in.w, 1);
        line_draw(sf, row, k, pg->hue, s_sel == k);
        hit_add(row, k, -1);
    }
    if (!s_vis_n) ls_dui_empty(sf, tui_rect_make(in.x, in.y + 1, in.w, in.h - 1),
                               s_page == SETP_FIND ? "No setting has that word." : "Nothing to set here on this board.", NULL);
    if (panel) {
        const tui_rect pgx = ls_dui_group(sf, tui_rect_make(rr.x, rr.y + rr.h - ph, rr.w, ph), "Now");
        pg->panel(sf, tui_rect_make(pgx.x + 1, pgx.y, pgx.w - 2, pgx.h), pg->hue);
    }
    /* what the chosen row does */
    if (s_sel < s_vis_n && s_vis[s_sel].it && help_for(s_vis[s_sel].it->label)[0] != '~') ls_tui_status_set(ls_tr(help_for(s_vis[s_sel].it->label)), NULL);
    else if (s_page == SETP_ROOT && s_sel >= s_vis_n && s_sel < E_FIND) ls_tui_status_set(ls_tr(SET_PAGES[s_sel - s_vis_n + 1].what), NULL);
}
#endif /* LS_TUI_HAS_COMPACT */

static void draw(tui_surface *sf, tui_rect area)
{
    if (ls_report_sheet_active()) { ls_report_sheet_draw(sf, area); return; }
    if (s_typing) {                                 /* the list narrows with every letter */
        const char *t = ls_keyboard_text();
        if (t && strcmp(t, s_find)) find_typed(t);
        s_typing = ls_keyboard_active();
    }
    const set_page_t *pg = page_get();
    s_hit_n = s_ans_n = 0;
    s_back.w = s_findkey.w = 0;
    /* a held finger on a slider, against where it was drawn last frame */
    lv_follow(QUICK_ITEMS);
    s_lv[0].w = s_lv[1].w = 0;
    memset(s_two.name, 0, sizeof(s_two.name));
    if (s_page == SETP_POWER || s_page == SETP_FIND) services_refresh();
    const int n = entries();
    if (s_sel >= n) s_sel = n ? n - 1 : 0;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && area.w >= 40 && area.h >= 8) { draw_desk(sf, tui_rect_make(area.x + 1, area.y, area.w - 2, area.h), pg); return; }
#endif
    if (ls_tui_is_square()) { draw_square(sf, area, pg); return; }
    ls_panel_box(sf, area, NULL, pg->hue);
    if (area.h < 6 || area.w < 18) return;
    const tui_rect body = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, area.h - 2);
    /* the desk form, and a pane too small for boxes: a line a setting */
    if (ls_tui_compact() || body.w < 30 || body.h < 14) { draw_compact(sf, body, pg); return; }
    if (s_page == SETP_ROOT) draw_root(sf, body);
    else if (s_page == SETP_FIND) draw_find(sf, body);
    else draw_page(sf, body, pg);
}

/* ---- input ------------------------------------------------------------------ */

static void press(int k)
{
    const item_t *it = s_vis[k].it;
    if (!it) { ls_app_open(s_vis[k].app); return; }
    if (it->next != ap_next) s_ap_armed = false;
    it->next();
}

/* One along, either way; it stops at the ends. */
static bool row_step(const item_t *it, int dir)
{
    if (it->step) { it->step(dir); return true; }
    if (!it->opt) return false;
    const char *t;
    const int to = it->opt(OPT_AT, 0, NULL) + dir;
    if (to >= 0 && it->opt(OPT_NAME, to, &t)) (void)it->opt(OPT_PICK, to, NULL);
    return true;
}

static bool key(ls_tk_t k, char ch)
{
    if (ls_report_sheet_active()) return ls_report_sheet_key(k, ch);
    const int n = entries();
    if (k == LS_TK_CHAR && (ch > ' ' || (ch == ' ' && s_page == SETP_FIND && s_find[0]))) {
        find_open(false);                       /* a letter anywhere here starts looking */
        const size_t at = strlen(s_find);
        if (at + 1 < sizeof(s_find)) { s_find[at] = ch; s_find[at + 1] = 0; }
        s_sel = s_first = 0;
        return true;
    }
    if (k == LS_TK_BACKSPACE && s_page == SETP_FIND && s_find[0]) {
        s_find[strlen(s_find) - 1] = 0;
        s_sel = s_first = 0;
        return true;
    }
    if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) {
        if (s_page == SETP_ROOT) return false;
        page_open(SETP_ROOT);
        return true;
    }
    if (n <= 0) return false;
    if (s_sel >= n) s_sel = 0;
    const item_t *it = s_sel < s_vis_n ? s_vis[s_sel].it : NULL;
    switch (k) {
    case LS_TK_UP:    s_sel = (s_sel + n - 1) % n; s_follow = true; return true;
    case LS_TK_DOWN:  s_sel = (s_sel + 1) % n;     s_follow = true; return true;
    case LS_TK_ENTER:
        if (s_sel < s_vis_n) press(s_sel);
        else if (s_sel == E_FIND) find_open(true);
        else page_open(s_sel - s_vis_n + 1);
        return true;
    case LS_TK_LEFT:
    case LS_TK_RIGHT: {
        const int dir = k == LS_TK_LEFT ? -1 : 1;
        return it && row_step(it, dir);
    }
    default: return false;
    }
}

/* One press sets it. An answer of a choice is set by its own key; everything
   else is a level or a switch, so there is nothing a second press would
   confirm (the hotspot's new password is the one exception, and arms itself). */
static bool touch(int col, int row)
{
    if (ls_report_sheet_active()) return ls_report_sheet_touch(col, row);
    /* The finger that dragged a slider or the list, coming up within a tap's
       reach of where it went down: the drag has done its work already. */
    if (ls_levels_pick(&s_two, col, row)) { s_sel = s_two.sel; return true; }
    if (ls_slider_drag_tap_is_lift(&s_lvl[0].drag) || ls_slider_drag_tap_is_lift(&s_lvl[1].drag) || ls_drag_scroll_tap_is_lift(&s_drag)) return true;
    if (s_back.w && tui_rect_contains(s_back, col, row)) { page_open(SETP_ROOT); return true; }
    if (s_findkey.w && tui_rect_contains(s_findkey, col, row)) { find_open(true); return true; }
    for (int i = 0; i < s_ans_n; i++)
        if (tui_rect_contains(s_ans[i].r, col, row) && s_ans[i].k < s_vis_n) {
            const item_t *it = s_vis[s_sel = s_ans[i].k].it;
            s_ap_armed = false;
            if (it && it->opt) (void)it->opt(OPT_PICK, s_ans[i].i, NULL);
            return true;
        }
    for (int h = 0; h < s_hit_n; h++) {
        const hit_t *t = &s_hit[h];
        if (!tui_rect_contains(t->r, col, row)) continue;
        if (t->page == HIT_REPORT) { ls_report_sheet_open(); return true; }
        if (t->page > 0) {
            const int at = t->item;
            page_open(t->page);
            s_sel = at < s_vis_n ? at : 0;
            s_follow = true;
            return true;
        }
        if (t->item < 0 || t->item >= s_vis_n) return true;
        const item_t *it = s_vis[s_sel = t->item].it;
        /* a slider card: - and + step, the bars set the level */
        if (lv_of(it) >= 0 && lv_touch(lv_of(it), it, col, row)) {
            s_ap_armed = false;
            return true;
        }
        if (it && (it->step || (it->opt && s_dec[s_sel].w))) {
            /* the keys step it; elsewhere the left half steps down and the
               right half up, so a finger does not have to find the keys */
            if (tui_rect_contains(s_dec[s_sel], col, row)) row_step(it, -1);
            else if (tui_rect_contains(s_inc[s_sel], col, row)) row_step(it, 1);
            else if (!ls_tui_compact()) row_step(it, col < t->r.x + t->r.w / 2 ? -1 : 1);
            s_ap_armed = false;
            return true;
        }
        press(s_sel);
        return true;
    }
    /* A miss is a miss. */
    return true;
}

/* Settings opens on its first page every time. */
static void enter(void)
{
    s_ap_armed = false;
    s_page = SETP_ROOT;
    s_sel = s_first = 0;
    visible_refresh();
}

/* Leaving under a finger still on a slider saves the level it set. */
static void leave(void)
{
    for (int i = 0; i < 2; i++)
        if (ls_slider_drag_drop(&s_lvl[i].drag)) QUICK_ITEMS[i].set(QUICK_ITEMS[i].pct());
}

static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!ls_tui_is_square() || ls_report_sheet_active() || s_page <= SETP_ROOT || !dx) return false;
    page_open(dx < 0 ? s_page % N_CARDS + 1 : (s_page + N_CARDS - 2) % N_CARDS + 1);
    return true;
}

const ls_tui_screen_t ls_scr_settings = {
    .swipe = swipe,
    .name = "SET",
    .hint = "A-Z find a setting  ENTER open or change  < > change  ESC back",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
};
