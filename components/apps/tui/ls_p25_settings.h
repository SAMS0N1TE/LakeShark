#ifndef LS_P25_SETTINGS_H
#define LS_P25_SETTINGS_H
/* Reserved OPTIONS id; the screen owner places the row. */
#define LS_P25_SETTING_GPS_SITES 27
/* Trunk following: ids after GPS sites, placed by the screen owner. */
#define LS_P25_SETTING_LINGER      28
#define LS_P25_SETTING_LAST_GRANT  29
#define LS_P25_SETTING_THIS_SYSTEM 30
#define LS_P25_SETTING_FOLLOW_HERE 31
#define LS_P25_SETTING_FORGET_LIST 32
#include "lakeshark_backend.h"
#include "p25_demod_control.h"
#include "p25_p2_runtime.h"
#include "ls_numpad.h"
#include "p25_program.h"
static bool ps_lr_receiver(void)
{
    /* RX publishes lora_rx; the fallback selector reads cached board identity.
       These display paths must never query live LoRa status (capture owns SPI). */
    return P25.lora_rx || ls_rsel_effective(LS_RSEL_P25) == LS_RSEL_LORA;
}
static bool ps_sx_receiver(void)
{
    return P25.lora_rx && !P25.lr_iq_active;
}
static int ps_volume(void)
{
    ls_val_t v;
    return ls_value_read("sys.volume", &v, NULL) ? (int)v.i : 0;
}
static bool ps_set_action(const char *name, double value, bool integer)
{
    ls_args_t args = {.n = 1};
    ls_val_t result;
    args.v[0].kind = integer ? LS_VAL_INT : LS_VAL_FLOAT;
    if (integer)
        args.v[0].i = (int)value;
    else
        args.v[0].f = (float)value;
    return ls_action_call(name, &args, &result, ls_quick_grant_builtin()) == LS_ACT_OK;
}

static int ps_selected;
static void ps_value(int i, char *out, size_t n)
{
    p25_cqpsk_config_t cfg;
    bool pending;
    switch (i) {
    case LS_P25_SETTING_GPS_SITES: {
        ls_val_t v;
        snprintf(out, n, "%s", ls_value_read("p25.geo.enabled", &v, NULL) && v.i ? "ON" : "OFF");
        break;
    }
    case 0:
        snprintf(out, n, "%s", lakeshark_p25_mode_name());
        break;
    case 1:
        snprintf(out, n, "%s", lakeshark_p25_polarity_inverted() ? "INVERTED" : "NORMAL");
        break;
    case 2:
        snprintf(out, n, "%s", (ps_lr_receiver() || lakeshark_p25_agc_enabled()) ? "ON" : "OFF");
        break;
    case 3:
        if (ps_sx_receiver()) snprintf(out,n,"SX1262 / fixed");
        else if (ps_lr_receiver()) snprintf(out, n, "AUTO (fixed IQ path)");
        else snprintf(out, n, "%.1f", lakeshark_p25_gain_tenths() / 10.0);
        break;
    case 4:
        snprintf(out, n, "%d", ps_volume());
        break;
    case 5:
        snprintf(out, n, "%d", lakeshark_p25_voice_gate());
        break;
    case 6:
        snprintf(out, n, "%s", lakeshark_p25_beep_enabled() ? "ON" : "OFF");
        break;
    case 7:
        snprintf(out, n, "%s", p25_get_auto_follow() ? "ON" : "OFF");
        break;
    case 8:
        snprintf(out, n, "%s", p25_get_leave_on_encrypted() ? "ON" : "OFF");
        break;
    case 9:
        snprintf(out, n, "%u", p25_get_encrypted_skip_ms() / 1000);
        break;
    case 10:
    case 11:
        p25_get_cqpsk_config(&cfg, &pending);
        snprintf(out, n, i == 10 ? "%.8f%s" : "%.4f%s",
                 i == 10 ? cfg.timing_gain : cfg.carrier_gain, pending ? " QUEUED" : "");
        break;
    case 13:
        snprintf(out, n, "%d", scan_engine_get_threshold_pct());
        break;
    case 14:
        snprintf(out, n, "%d", scan_engine_get_hang_ms());
        break;
    case 15:
        snprintf(out,n,"%s",ps_sx_receiver()?"N/A (C4FM)":p25_p2_enabled()?"ON / MANUAL VOICE":"OFF");
        break;
    case 17:
        snprintf(out, n, "%s", ps_sx_receiver()?"N/A (C4FM)":p25_get_phase2_follow() ? "ON" : "OFF");
        break;
    case LS_P25_SETTING_LINGER: snprintf(out, n, "%u", p25_get_follow_linger_ms()); break;
    case LS_P25_SETTING_LAST_GRANT: {
        if (!P25.follow_last_us) { snprintf(out, n, "none yet"); break; }
        const long age = (long)((esp_timer_get_time() - P25.follow_last_us) / 1000000LL);
        snprintf(out, n, "%s, %lds ago", P25.follow_last_text, age);
        break;
    }
    case LS_P25_SETTING_THIS_SYSTEM: {
        char here[16];
        if (P25.here_sys.valid && P25.here_sys.wacn)
            snprintf(here, sizeof(here), "%05lX-%03X", (unsigned long)P25.here_sys.wacn,
                     (unsigned)P25.here_sys.sysid);
        else if (P25.here_sys.valid)
            snprintf(here, sizeof(here), "SYS %03X", (unsigned)P25.here_sys.sysid);
        else
            snprintf(here, sizeof(here), "not named yet");
        const unsigned rules = P25.lockout_count + P25.allow_count + (P25.hold_tg ? 1u : 0u);
        snprintf(out, n, "%s / %s", here,
                 !P25.roster_applies ? "list off here"
                 : rules || P25.list_mode || P25.roster_follow_off ? "own list" : "follow all");
        break;
    }
    case LS_P25_SETTING_FOLLOW_HERE:
        snprintf(out, n, "%s", P25.roster_follow_off && P25.roster_applies ? "OFF HERE" : "ON");
        break;
    case 18: if (P25.hold_tg) snprintf(out, n, "TG %u", P25.hold_tg); else snprintf(out, n, "OFF"); break;
    case 19: snprintf(out, n, "TG %u", P25.grant_on_traffic ? P25.grant_talkgroup : (unsigned)P25.dsd_tg); break;
    case 24: snprintf(out, n, "%s", p25_program_survey_active_now() ? LS_KEYS("RUNNING / ENTER cancels", "RUNNING / tap to cancel") : LS_KEYS("ENTER starts", "tap to start")); break;
    case 25: case 26: snprintf(out, n, "%u >", i == 25 ? P25.lockout_count : P25.allow_count); break;
    case 16: {
        /* The system name is what the operator recognises; the path is what
           they chose. Neither is useful before a profile has ever loaded, so
           say that instead of showing an empty field. */
        const p25_program_t *ps = p25_program_session();
        if (ps && ps->active_valid && ps->active.system_name[0])
            snprintf(out, n, "%s", ps->active.system_name);
        else if (ps && ps->active_valid)
            snprintf(out, n, "loaded");
        else
            snprintf(out, n, LS_KEYS("none / ENTER chooses", "none"));
        break;
    }
    }
}
/* OPTIONS holds a typed value to the row's range first. One the store
   refuses is not taken: the row goes on showing the old one. */
static void ps_number(double v)
{
    const unsigned whole = v >= 0 ? (unsigned)v : 0;
    const bool tg = v == whole && whole >= 1 && whole <= 65535;
    switch (ps_selected) {
    case 3: if (!ps_lr_receiver()) (void)ps_set_action("p25.gain", v, false); break;
    case 4: (void)ps_set_action("audio.volume", v, true); break;
    case 5: lakeshark_p25_set_voice_gate((int)v); break;
    case 9: (void)p25_set_encrypted_skip_ms((unsigned)(v * 1000)); break;
    case 13: scan_engine_set_threshold_pct((int)v); break;
    case 14: scan_engine_set_hang_ms((int)v); break;
    case 20: if (tg) (void)p25_ui_lockout_remove((uint16_t)whole); break;
    case 22: case 23:
        if (tg) (void)p25_ui_policy(ps_selected == 22 ? P25_UI_ALLOW_ADD : P25_UI_ALLOW_REMOVE, (uint16_t)whole);
        break;
    case LS_P25_SETTING_LINGER: if (v == whole) (void)p25_set_follow_linger_ms(whole); break;
    }
}
static bool ps_list_allow;
static unsigned ps_list_first;
static void ps_list_page(void);
static void ps_list_done(int index)
{
    if (index == LS_PICKER_MAX - 1) {
        ps_list_first = ps_list_first ? 0 : LS_PICKER_MAX - 1;
        ps_list_page();
    }
}
static void ps_list_page(void)
{
    ls_picker_open(ps_list_allow ? "P25 ALLOWED TALKGROUPS" : "P25 LOCKED OUT TALKGROUPS", ps_list_done);
    const uint16_t *list = ps_list_allow ? P25.allow : P25.lockout;
    unsigned count = ps_list_allow ? P25.allow_count : P25.lockout_count;
    unsigned last = ps_list_first + LS_PICKER_MAX - 1;
    for (unsigned i = ps_list_first; i < count && i < last && i < 64; i++) {
        char label[32]; snprintf(label, sizeof(label), "TG %u", list[i]);
        ls_picker_add(label, "Use Remove TG to edit");
    }
    if (!ps_list_first && count > last) ls_picker_add("MORE", "Remaining talkgroups");
    ls_picker_empty_reason("No talkgroups in this list");
}
static void ps_list(bool allow)
{
    ps_list_allow = allow; ps_list_first = 0; ps_list_page();
}
/* direction sets a switch on (1) or off (-1) and steps a loop gain. The rest
   are plain actions and take no direction. */
static void ps_change(int direction)
{
    const bool on = direction > 0;
    ls_args_t none = {.n = 0};
    ls_val_t v;
    switch (ps_selected) {
    case LS_P25_SETTING_GPS_SITES:
        if (!ls_value_read("p25.geo.enabled", &v, NULL) || (v.i != 0) != on)
            (void)ls_action_call("p25.geo.toggle", &none, &v, ls_quick_grant_builtin());
        break;
    case 1: if (lakeshark_p25_polarity_inverted() != on) lakeshark_p25_toggle_polarity(); break;
    /* The LR2021 path sets its own gain. */
    case 2: if (!ps_lr_receiver() && lakeshark_p25_agc_enabled() != on) lakeshark_p25_agc(); break;
    case 6: if (lakeshark_p25_beep_enabled() != on) lakeshark_p25_beep_toggle(); break;
    case 7: (void)p25_set_auto_follow(on); break;
    case 8: (void)p25_set_leave_on_encrypted(on); break;
    case 10: (void)p25_step_cqpsk_timing(direction); break;
    case 11: (void)p25_step_cqpsk_carrier(direction); break;
    case 12: (void)p25_reset_cqpsk_config(); break;
    case 16: (void)ls_action_call("p25.profile", &none, &v, ls_quick_grant_builtin()); break;
    case LS_P25_SETTING_FOLLOW_HERE: (void)p25_set_follow_here(on); break;
    case LS_P25_SETTING_FORGET_LIST: (void)p25_forget_system_roster(); break;
    case 18: (void)p25_ui_hold_toggle(); break;
    case 19: (void)p25_ui_lockout_current(); break;
    case 24:
        if (p25_program_survey_active_now()) (void)p25_program_survey_cancel_now(P25_SURVEY_CANCEL_MANUAL_TUNE);
        else (void)p25_program_survey_start_now();
        break;
    case 25: case 26: ps_list(ps_selected == 26); break;
    /* The SX1262 receives Phase I C4FM only. */
    case 17: if (!ps_sx_receiver()) p25_set_phase2_follow(on); break;
    case 15:
        if (ps_sx_receiver()) break;
        scan_engine_stop();
        p25_p2_enable(on);
        break;
    }
}
#endif
