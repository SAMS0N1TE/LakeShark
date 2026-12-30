/* FALLS: the waterfall as a tool in its own right. */

#include "audio/audio_out.h"
#include "../../ls_tui_screen.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "../../ls_tui_ui.h"
#include "../../ls_key_face.h"
#include "../../ls_deskframe.h"
#include "../../ls_waterfall.h"
#include "../../ls_wf_source.h"
#include "w16_spec.h"
#include "../../ls_slide.h"
#include "../../ls_radio_panel.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_action_signal.h"
#include "../../ls_rffe_ui.h"
#include "../../ls_field.h"
#include "../../ls_skyview.h"
#include "ls_gps.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "../../ls_quick.h"
#include "apps/fm/fm_state.h"
#include "p25_state.h"
#include "apps/fm/fm_mode_label.h"
#include "ls_textpack.h"
#include "ls_lora.h"
#include "ls_sigid_live.h"
#include "../../ls_freqs.h"
#include "../../ls_square_tune.h"
#include "../../ls_i18n.h"
#include "lakeshark_backend.h"
#include "../../ls_wf_drag.h"
#include "../../ls_rf_panel.h"
#include "apps/fm/fm_hf.h"
#include "settings.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_braille.h"

/* The SDRs and the LoRa chip draw a spectrum; the other radios use honest
   passive data views until their spectrum adapters are available. */
typedef struct { ls_rsel_radio_t radio; const char *detail; ls_field_source_t field; } data_source_t;
static const data_source_t data_sources[] = {
    {LS_RSEL_CC1101, "Passive receiver data", LS_FIELD_CC1101},
    {LS_RSEL_GPS, "Satellite signal levels", LS_FIELD_NONE},
    {LS_RSEL_NRF24, "Passive survey data", LS_FIELD_NRF24},
    {LS_RSEL_NFC, "Field data", LS_FIELD_NFC},
    {LS_RSEL_WIFI, "Link data", LS_FIELD_WIFI},
    {LS_RSEL_BLE, "Link data", LS_FIELD_BLE},
};
#define DATA_COUNT ((int)(sizeof(data_sources)/sizeof(data_sources[0])))
static int s_data = -1;
static int s_satellite;
static char s_hint[96] = "R radio";
static EXT_RAM_BSS_ATTR ls_gps_state_t s_gps;
/* The SDR last chosen here, for the button while no receiver holds one. */
static ls_rsel_radio_t s_sdr = LS_RSEL_SDR_RTL;

static int data_of(ls_rsel_radio_t r)
{
    for (int i = 0; i < DATA_COUNT; i++) if (data_sources[i].radio == r) return i;
    return -1;
}

/* What the screen is showing, as a radio: a data view's radio, the LoRa
   chip's sweep, or the SDR a receiver holds. */
static ls_rsel_radio_t in_use(void)
{
    if (s_data >= 0) return data_sources[s_data].radio;
    if (ls_wf_source_get() == LS_WF_SRC_LORA) return LS_RSEL_LORA;
    if (ls_wf_source_get() == LS_WF_SRC_P25)
        return ls_rsel_effective(LS_RSEL_P25);
    if (ls_wf_source_get() == LS_WF_SRC_FM)
        return ls_rsel_effective(LS_RSEL_FM);
    ls_rsel_radio_t r = ls_rsel_sdr_held_by("fm");
    if (r == LS_RSEL_NONE) r = ls_rsel_sdr_held_by("p25");
    return r != LS_RSEL_NONE ? r : s_sdr;
}

static const char *radio_name(void)
{
    return in_use() == LS_RSEL_LORA && ls_wf_source_w16() ? "W16" : ls_rsel_name(in_use());
}
static ls_btn_t radio_button(void)
{
    ls_btn_t b = ls_rsel_button(LS_RSEL_WATERFALL);
    if (in_use() == LS_RSEL_LORA && ls_wf_source_w16()) b.value = "W16";
    return b;
}

static bool show_data(int data)
{
    if (!ls_field_start() || !ls_field_source(data_sources[data].field)) return false;
    ls_wf_source_release();
    ls_field_watch(true);
    s_data = data; s_satellite = 0;
    return true;
}

/* Some host screen builds have no receiver service. */
#pragma weak ls_sigid_start
#pragma weak ls_sigid_poll
#pragma weak ls_sigid_cancel
#pragma weak ls_sigid_reason
enum { ID_IDLE, ID_RUN, ID_DONE, ID_FAIL };
static int s_id;
static bool s_id_direct;
static ls_sigid_job_t *s_id_job;
static uint64_t s_id_hz;
static esp_err_t s_id_err;
static int64_t s_id_at;
static tui_rect s_id_card;
EXT_RAM_BSS_ATTR static sigid_result_t s_id_res;

static unsigned id_radio(void)
{
    ls_rsel_radio_t radio = in_use();
    ls_wf_src_t src = ls_wf_source_get();
    if (src == LS_WF_SRC_FM || src == LS_WF_SRC_P25) {
        bool fm = src == LS_WF_SRC_FM;
        if (fm ? FM.lr_iq_active : P25.lr_iq_active) radio = LS_RSEL_LORA;
        else {
            ls_rsel_radio_t held = ls_rsel_sdr_held_by(fm ? "fm" : "p25");
            if (held != LS_RSEL_NONE) radio = held;
        }
    }
    switch (radio) {
    case LS_RSEL_SDR_RTL: return LS_TM_RADIO_RTL;
    case LS_RSEL_SDR_HACKRF: return LS_TM_RADIO_HACKRF;
    case LS_RSEL_LORA: return ls_lora_chip() == LS_LORA_CHIP_LR20XX ? LS_TM_RADIO_LR2021 : 0;
    default: return 0;
    }
}

static bool id_available(void) { return ls_sigid_start && id_radio(); }

static void id_task(void)
{
    if (s_id != ID_RUN || !ls_sigid_poll(&s_id_job, &s_id_res, &s_id_err)) return;
    if (!s_id_err) s_id_hz = s_id_res.center_hz;
    s_id_at = esp_timer_get_time();
    s_id = s_id_err ? ID_FAIL : ID_DONE;
}

static void identify(void)
{
    if (s_id == ID_RUN || !id_available()) return;
    unsigned radio = id_radio();
    s_id_hz = ls_wf_marker_hz();
    s_id_direct = false;
    s_id_err = ls_sigid_start(radio, s_id_hz, 600, false, &s_id_job);
    if (s_id_err == ESP_ERR_NOT_FOUND && radio == LS_TM_RADIO_LR2021) {
        s_id_err = ls_sigid_start(LS_TM_RADIO_NONE, s_id_hz, 600, false, &s_id_job);
        if (s_id_err == ESP_ERR_NOT_FOUND && s_id_hz && ls_wf_source_get() == LS_WF_SRC_LORA &&
            ls_wf_source_yield_lr_sweep()) {
            s_id_direct = true;
            s_id_err = ls_sigid_start(radio, s_id_hz, 600, true, &s_id_job);
        }
    }
    s_id_at = esp_timer_get_time();
    s_id = s_id_err ? ID_FAIL : ID_RUN;
}

/* The card answers for one frequency: on a band or radio change it goes, or
   a 446 MHz answer stayed up over the US915 sweep for its 20 s. */
static void id_close(void)
{
    if (s_id_job) ls_sigid_cancel(&s_id_job);
    s_id = ID_IDLE;
}

/* A small picture of each class: what its signal looks like in time. */
static const char *id_glyph(sigid_class_t m, int row)
{
    static const char *const G[][3] = {
        [SIGID_UNKNOWN] = { "  ??  ", " ?  ? ", "  ??  " },
        [SIGID_NOISE]   = { " . :. ", ".: . :", " :. . " },
        [SIGID_CW]      = { "      ", "------", "      " },
        [SIGID_OOK]     = { "#_##__", "#_##__", "#_##__" },
        [SIGID_FSK2]    = { "-_-__-", "_-_--_", "      " },
        [SIGID_FSK4]    = { "=-_~=_", "~_=-~=", "      " },
        [SIGID_LORA]    = { "  / / ", " /|/| ", "/ |/ |" },
        [SIGID_FM]      = { "~ ~~ ~", "~~ ~~~", " ~ ~ ~" },
        [SIGID_AFSK]    = { "~_~__~", "_~_~~_", "      " },
        [SIGID_DBPSK]   = { "-|_|-|", "      ", "      " },
        [SIGID_WIDE]    = { "######", "######", "######" },
        [SIGID_154]     = { "<>o<>o", "o<>o<>", "      " },
        [SIGID_ASK]     = { "=_==_=", "-_--_-", "      " },
    };
    const unsigned i = (unsigned)m < sizeof(G) / sizeof(G[0]) ? (unsigned)m : SIGID_UNKNOWN;
    return G[i][row];
}

static uint8_t id_hue(sigid_class_t m)
{
    switch (m) {
    case SIGID_LORA: return TUI_MAGENTA;
    case SIGID_OOK: case SIGID_ASK: return TUI_YELLOW;
    case SIGID_FSK2: case SIGID_FSK4: case SIGID_AFSK: return TUI_GREEN;
    case SIGID_FM: case SIGID_CW: return TUI_CYAN;
    case SIGID_154: case SIGID_DBPSK: return TUI_BLUE;
    case SIGID_WIDE: return TUI_RED;
    default: return TUI_WHITE;
    }
}

/* The answer as a card over the top of the waterfall. */
static void id_draw(tui_surface *sf, tui_rect body)
{
    if (s_id == ID_IDLE) { s_id_card = tui_rect_make(0, 0, 0, 0); return; }
    char t[96];
    const int w = body.w < 58 ? body.w : 58, h = s_id == ID_DONE ? 10 : 4;
    const tui_rect r = tui_rect_make(body.x + (body.w - w) / 2, body.y + 1, w, h);
    s_id_card = r;
    tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (s_id_hz) snprintf(t, sizeof(t), "WHAT IS THAT  %.4f MHz", s_id_hz / 1e6);
    else snprintf(t, sizeof(t), "WHAT IS THAT  strongest signal");
    ls_panel_box(sf, r, t, s_id == ID_FAIL ? TUI_RED : TUI_YELLOW);
    const tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    if (s_id == ID_RUN) {
        tui_put_str(sf, in, in.x + 1, in.y, "listening for 600 ms...", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        return;
    }
    if (s_id == ID_FAIL) {
        snprintf(t, sizeof(t), "could not listen: %s", ls_sigid_reason(s_id_err));
        tui_put_str(sf, in, in.x + 1, in.y, t, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        if (!ls_tui_is_square()) tui_put_str(sf, in, in.x + 1, in.y + 1, "tap to close", LS_ATTR_DIM);
        return;
    }
    const sigid_result_t *res = &s_id_res;
    const uint8_t hue = id_hue(res->modulation);
    for (int g = 0; g < 3; g++) tui_put_str(sf, in, in.x + 1, in.y + g, id_glyph(res->modulation, g), TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    /* the guesses, each with its confidence as a ladder */
    const int bw = in.w - 30 > 4 ? (in.w - 30 < 16 ? in.w - 30 : 16) : 4;
    for (unsigned i = 0; i < res->count && i < 3; i++) {
        const sigid_candidate_t *c = &res->top[i];
        snprintf(t, sizeof(t), "%-14.14s %3u", c->label, c->confidence);
        tui_put_str(sf, in, in.x + 9, in.y + (int)i, t, i == 0 ? TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
        const int lit = (int)(c->confidence * (unsigned)bw / 100u);
        for (int k = 0; k < bw; k++)
            tui_put_char(sf, in, in.x + 28 + k, in.y + (int)i, k < lit ? '=' : '.', k < lit ? TUI_ATTR(i == 0 ? hue | TUI_BRIGHT : hue, TUI_BLACK) : LS_ATTR_DIM);
    }
    if (!res->count) tui_put_str(sf, in, in.x + 9, in.y, "nothing I know", LS_ATTR_DIM);
    if (res->count && res->top[0].who[0]) {
        snprintf(t, sizeof(t), "> %s", res->top[0].who);
        tui_put_str(sf, in, in.x + 1, in.y + 3, t, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }
    if (res->count && res->top[0].why[0]) {
        snprintf(t, sizeof(t), "why: %s", res->top[0].why);
        tui_put_str(sf, in, in.x + 1, in.y + 4, t, TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    }
    /* what it measured */
    const sigid_features_t *f = &res->features;
    int n = snprintf(t, sizeof(t), "BW %.1fk", f->bw20_hz / 1000.0);
    if (f->sf) n += snprintf(t + n, sizeof(t) - n, "  SF%u/%.1fk", f->sf, f->lora_bw_hz / 1000.0);
    if (f->symbol_hz > 0) n += snprintf(t + n, sizeof(t) - n, "  %.0f Bd", (double)f->symbol_hz);
    if (f->tones > 1) n += snprintf(t + n, sizeof(t) - n, "  %u tones %.1fk apart", f->tones, f->spacing_hz / 1000.0);
    tui_put_str(sf, in, in.x + 1, in.y + 5, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    /* Noise is an answer about the 600 ms, not the band: a mesh packet comes
       and goes, so say when to try again rather than count noise bursts. */
    if (res->modulation == SIGID_NOISE)
        snprintf(t, sizeof(t), "nothing above the noise: IDENTIFY while it sends");
    else
        snprintf(t, sizeof(t), "%s  %lu burst%s  longest %.0f ms  duty %.0f%%", f->continuous ? "continuous" : "bursty",
                 (unsigned long)f->bursts, f->bursts == 1 ? "" : "s", (double)f->burst_ms, (double)(f->duty * 100.0f));
    tui_put_str(sf, in, in.x + 1, in.y + 6, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), ls_tui_is_square() ? "%s pack, %u signatures%s%s" : "%s pack, %u signatures%s%s  -  tap to close", res->custom_pack ? "card" : "built-in", res->pack_rows,
             res->context.cc[0] ? ", " : "", res->context.cc);
    tui_put_str(sf, in, in.x + 1, in.y + 7, t, LS_ATTR_DIM);
}

#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
#define WIDE_OWNER C6_FALLS
#include "../../ls_c6_wide.inc"
#endif
static void enter(void)
{
    s_data = -1;
    ls_rsel_track(LS_RSEL_WATERFALL, in_use);
    /* The radio chosen last time, without starting a receiver: an SDR
       follows whichever receiver is running, and starting one stays a
       choice made here. */
    const ls_rsel_radio_t saved = ls_rsel_saved(LS_RSEL_WATERFALL);
    if (saved == LS_RSEL_SDR_RTL || saved == LS_RSEL_SDR_HACKRF) s_sdr = saved;
    const int data = data_of(saved);
    if (saved == LS_RSEL_LORA && !ls_wf_source_blocked(LS_WF_SRC_LORA)) ls_wf_source_select(LS_WF_SRC_LORA);
    else ls_wf_source_select(LS_WF_SRC_AUTO);
    if (data >= 0) show_data(data);
}
static void leave(void)
{
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    wide_end();
#endif

    if (s_id_job) ls_sigid_cancel(&s_id_job);
    if (s_data >= 0) ls_field_watch(false);
    s_data = -1;
    ls_wf_source_release();
    s_id = ID_IDLE;
}


/* WHICH RADIO, as one button that opens a list. */

static const fm_mode_t MODES[] = {
    FM_MODE_LISTEN, FM_MODE_WFM, FM_MODE_AM, FM_MODE_POCSAG, FM_MODE_FLEX, FM_MODE_ACARS,
};

static void pick(ls_wf_src_t src);

/* The FM receiver's modes, and P25 after them: both are what an SDR here
   can be listening as. */
#define MODE_COUNT ((int)(sizeof(MODES) / sizeof(MODES[0])))
static void mode_picked(int index)
{
    if (index == MODE_COUNT) { pick(LS_WF_SRC_P25); return; }
    if (index < 0 || index >= MODE_COUNT) return;
    if (ls_wf_source_get() != LS_WF_SRC_FM) pick(LS_WF_SRC_FM);
    ls_args_t args = {.n = 1};
    args.v[0].kind = LS_VAL_TEXT;
    args.v[0].s = fm_mode_command_name(MODES[index]);
    ls_val_t result;
    ls_action_call("fm.submode", &args, &result, ls_quick_grant_builtin());
}

static void open_mode_picker(void)
{
    const ls_wf_src_t src = ls_wf_source_get();
    ls_picker_open("RECEIVER MODE", mode_picked);
    for (int i = 0; i < MODE_COUNT; ++i)
        ls_picker_add(fm_mode_label(MODES[i]), src == LS_WF_SRC_FM && FM.mode == MODES[i] ? "selected" : "");
    ls_picker_add("P25", src == LS_WF_SRC_P25 ? "selected" : "");
}

/* MODE's face: what the SDR is listening as. */
static const char *mode_face(void)
{
    switch (ls_wf_source_get()) {
    case LS_WF_SRC_FM:  return fm_mode_label(FM.mode);
    case LS_WF_SRC_P25: return "P25";
    case LS_WF_SRC_LORA: return "SWEEP";
    default:            return "ANY";
    }
}

static bool sdr_view(void)
{
    const ls_wf_src_t src = ls_wf_source_get();
    return s_data < 0 && src != LS_WF_SRC_LORA;
}

static void tune_fm(void)
{
    if (FM.mode == FM_MODE_SCAN) {
        ls_wf_fm_sweep(false);
    }
    const ls_quick_t tune = {.kind = LS_QUICK_ACTION, .action = "fm.tune"};
    ls_quick_fire(&tune, ls_quick_grant_builtin());
}
static char     s_flash[64];
/* Frames, not milliseconds - the same shape scr_mesh uses, and a screen that
   only exists while it is being drawn has no business reading a clock. */
static int      s_flash_ttl;
static void flash(const char *s) { snprintf(s_flash, sizeof(s_flash), "%s", s); s_flash_ttl = 90; }

/* What each source IS, as opposed to what it is called. */
static const char *source_detail(ls_wf_src_t src)
{
    switch (src) {
    case LS_WF_SRC_P25:
    case LS_WF_SRC_FM:   return ls_rsel_name(in_use());
    case LS_WF_SRC_LORA: return radio_name();
    default:             return "any running";
    }
}

static void pick(ls_wf_src_t src)
{
    const char *no = ls_wf_source_blocked(src);
    if (no) {
        snprintf(s_flash, sizeof(s_flash), "%s: %s",
                 ls_wf_source_label(src), no);
        s_flash_ttl = 90;
        return;
    }
    /* Choosing a radio starts it. The screen still starts nothing on
       its own - see the note on ls_wf_source_start. */
    if (!ls_wf_source_start(src)) {
        LS_SNPUTS(t_scr_falls_source_could_not_start, s_flash, sizeof(s_flash), "Source could not start"); s_flash_ttl=90; return;
    }
    id_close();
    if(s_data>=0) ls_field_watch(false);
    s_data=-1;
    snprintf(s_flash, sizeof(s_flash), "%s - %s",
             ls_wf_source_label(src), source_detail(src));
    s_flash_ttl = 40;
}

/* The receiver an SDR's spectrum comes from: P25 when it is the one
   running, otherwise FM. The chosen dongle becomes that receiver's own
   choice too - this spectrum is that receiver's - and a receiver holding
   the other one starts again on this one. */
static void pick_sdr(ls_rsel_radio_t radio)
{
    const char *claimed = ls_tui_radio_claimed();
    const bool p25 = claimed && !strcmp(claimed, "P25");
    const ls_rsel_job_t job = p25 ? LS_RSEL_P25 :
        FM.mode == FM_MODE_POCSAG || FM.mode == FM_MODE_FLEX ? LS_RSEL_PAGER :
        FM.mode == FM_MODE_ACARS ? LS_RSEL_ACARS : LS_RSEL_FM;
    if (s_data < 0 && ls_rsel_sdr_held_by(p25 ? "p25" : "fm") == radio) return;
    s_sdr = radio;
    ls_rsel_set(job, radio);
    const ls_rsel_radio_t held = ls_rsel_sdr_held_by(p25 ? "p25" : "fm");
    pick(p25 ? LS_WF_SRC_P25 : LS_WF_SRC_FM);
    if (held != LS_RSEL_NONE && held != radio) ls_rsel_restart_sdr();
}

static void picked(ls_rsel_radio_t radio)
{
    if (radio == LS_RSEL_SDR_RTL || radio == LS_RSEL_SDR_HACKRF) { pick_sdr(radio); return; }
    if (radio == LS_RSEL_LORA) { pick(LS_WF_SRC_LORA); return; }
    const int data = data_of(radio);
    if (data < 0) return;
    if (!show_data(data)) {
        ls_rsel_set(LS_RSEL_WATERFALL, in_use());
        LS_SNPUTS(t_scr_falls_stop_recording_before_changing, s_flash, sizeof(s_flash), "Stop recording before changing its source");
        s_flash_ttl=90; return;
    }
    s_flash[0]=0; s_flash_ttl=0;
}

static void preset_picked(int index)
{
    const ls_wf_src_t src = ls_wf_source_get();
    if (!ls_wf_preset_apply(src, index)) return;
    id_close();
    snprintf(s_flash, sizeof(s_flash), "%s - %s",
             ls_wf_source_label(src), ls_wf_preset_current(src));
    s_flash_ttl = 40;
}

static void open_preset_picker(void)
{
    const ls_wf_src_t src = ls_wf_source_get();
    const int n = ls_wf_preset_count(src);

    char title[24];
    snprintf(title, sizeof(title), "%s BAND", src == LS_WF_SRC_FM ? "RECEIVER" : ls_wf_source_label(src));
    ls_picker_open(title, preset_picked);
    for (int i = 0; i < n; i++)
        ls_picker_add(ls_wf_preset_label(src, i), ls_wf_preset_detail(src, i));

    /* An empty list with no sentence reads as a fault. For P25 it is not one
       - it means no profile has been programmed - and that is a different
       thing to be told. */
    const char *why = ls_wf_preset_none(src);
    if (why) ls_picker_empty_reason(why);
}

#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
static void wide_picked(int row) { if (!row) wide_open(NULL); }
static void open_radio_picker(void)
{
    static const ls_rsel_extra_t c6 = {"C6", "2.4 GHz"};
    ls_rsel_open_with(LS_RSEL_WATERFALL, picked, &c6, 1, wide_picked);
}
#else
static void open_radio_picker(void) { ls_rsel_open(LS_RSEL_WATERFALL, picked); }
#endif
static bool s_retry_visible;
static tui_rect s_radio_key;   /* a square face with nothing to show: the way out */

/* How many of the buttons below apply: RADIO alone for a data view, BAND
   for a spectrum, MODE for an SDR, and FM's TUNE and SWEEP when FM is it. */
static int base_count(void)
{
    if (s_data >= 0) return data_sources[s_data].field == LS_FIELD_NONE ? 3 : 1;
    if (ls_wf_source_get() == LS_WF_SRC_FM) return 5;
    return 3;
}
static bool id_button(void) { return s_data < 0 && id_available(); }
static int button_count(void) { return base_count() + (id_button() ? 1 : 0); }

/* The waterfall's display settings, while a spectrum is what is shown; a
   data view has none. */
static void keep_marker(void)
{
    const uint32_t hz = ls_wf_marker_hz();
    if (!hz) { flash(ls_tui_is_square() ? "No mark on the picture" : "No marker: tap the waterfall first"); return; }
    ls_freq_t e;
    memset(&e, 0, sizeof(e));
    e.hz = hz;
    const int m = ls_freq_mode_parse(mode_face());
    e.mode = (uint8_t)(m >= 0 ? m : LS_FM_NFM);
    e.lat_e5 = e.lon_e5 = LS_FREQ_NOWHERE;
    ls_gps_get(&s_gps);
    if (s_gps.fix) {
        e.lat_e5 = (int32_t)lround(s_gps.lat_deg * 1e5);
        e.lon_e5 = (int32_t)lround(s_gps.lon_deg * 1e5);
        e.radius_km = 25;
    }
    char mhz[16], msg[96];
    ls_freq_mhz_text(hz, mhz, sizeof(mhz));
    snprintf(e.name, sizeof(e.name), "FALLS %s", mhz);
    snprintf(e.group, sizeof(e.group), "MINE");
    snprintf(e.tags, sizeof(e.tags), "falls");
    ls_freqs_keep(&e, msg, sizeof(msg));
    flash(msg);
}

static void o_keep(const ls_opt_t *o) { (void)o; keep_marker(); }
static const char *o_keep_why(const ls_opt_t *o) { (void)o; return ls_wf_marker_hz() ? NULL : ls_tui_is_square() ? "no mark on the picture" : "no marker: tap the waterfall first"; }
static void o_keep_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const uint32_t hz = ls_wf_marker_hz();
    char mhz[16];
    if (hz) { ls_freq_mhz_text(hz, mhz, sizeof(mhz)); snprintf(out, n, "%s MHz", mhz); }
    else snprintf(out, n, "no marker");
}
static void o_capture(const ls_opt_t *o)
{
    (void)o;
    if (!ls_action_capture_signal(ls_wf_marker_hz()))
        flash("DISSECT is unavailable");
}
static void o_capture_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const uint32_t hz = ls_wf_marker_hz();
    char mhz[16];
    if (hz) ls_freq_mhz_text(hz, mhz, sizeof(mhz));
    snprintf(out, n, "%s", hz ? mhz : "no marker");
}
static ls_opt_t s_opt[4];
static ls_opt_ctx_t s_ctx;
static const ls_opt_t FACE_OPTS[] = {
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    WIDE_OPT,
#endif
    {.label = "MARKER TO FREQS", .kind = LS_OPT_ACTION, .act = o_keep, .show = o_keep_show, .why_not = o_keep_why},
    {.label = "CAPTURE", .kind = LS_OPT_ACTION, .act = o_capture, .show = o_capture_show,
     .why_not = o_keep_why, .leaves = true},
    LS_RFFE_MENUS,
};
static const ls_opt_ctx_t FACE_CTX = {
    .name = "FALLS", .job = LS_RSEL_WATERFALL, .radio = LS_RSEL_NONE, LS_OPT_ROWS(FACE_OPTS),
};

static const ls_opt_ctx_t *falls_options(void)
{
    if (s_data >= 0) return NULL;
    if (!ls_tui_compact()) return &FACE_CTX;
    const ls_opt_ctx_t *display = ls_wf_options();
    if (!display) return NULL;
    if (!s_ctx.name) {
        s_opt[0] = (ls_opt_t){.label = "MARKER TO FREQS", .kind = LS_OPT_ACTION, .act = o_keep, .show = o_keep_show, .why_not = o_keep_why};
        s_opt[1] = (ls_opt_t){.label = "DISPLAY", .kind = LS_OPT_MENU, .sub = display};
        s_ctx = *display;
        s_ctx.name = "FALLS";
        s_ctx.opt = s_opt;
        s_opt[2] = (ls_opt_t){.label = "CAPTURE", .kind = LS_OPT_ACTION, .act = o_capture,
                             .show = o_capture_show, .why_not = o_keep_why, .leaves = true};
        s_ctx.n = 3;
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
        s_opt[s_ctx.n++] = (ls_opt_t)WIDE_OPT;
#endif

    }
    return &s_ctx;
}

/* The buttons that apply, and OPTIONS after them when there is one. */
static int bar_count(void)
{
    return button_count() + (ls_opt_count(falls_options()) ? 1 : 0) + (s_data < 0 ? 1 : 0);
}

/* RADIO and MODE already identify the source beside BAND. Keep the unit
   visible even when the tray has only eight characters per value. */
static const char *band_value(ls_wf_src_t src, int room)
{
    const char *name=ls_wf_preset_current(src);
    if (src==LS_WF_SRC_LORA && name && (int)strlen(name)>room) {
        if (!strcmp(name,"LR CHIP 250k")) return "250 kHz";
        if (!strcmp(name,"LR SPAN 576k")) return "576 kHz";
        if (!strcmp(name,"LR IQ 125k")) return "125 kHz";
    }
    return name;
}

static void draw_buttons(tui_surface *sf, tui_rect r)
{
    const ls_wf_src_t src = ls_wf_source_get();
    const int columns = r.h==8 ? (bar_count()+1)/2 : bar_count();
    ls_btn_t buttons[] = {
        radio_button(),
        {"BAND", band_value(src,(r.w+1)/columns-2), 'n', false, ls_wf_preset_count(src) == 0},
        {"MODE", mode_face(), 'e', false, false},
        {"FREQ", "MHz", 't', false, false},
        {"SWEEP", FM.mode == FM_MODE_SCAN ? "ON" : "OFF", 'w', FM.mode == FM_MODE_SCAN, false},
        {0},
    };
    if (s_data >= 0 && data_sources[s_data].field == LS_FIELD_NONE) {
        buttons[1] = (ls_btn_t){"PREV", "satellite", 'k', false, false};
        buttons[2] = (ls_btn_t){"NEXT", "satellite", 'j', false, false};
    }
    ls_btn_t all[8];
    const int base = base_count();
    memcpy(all, buttons, sizeof(ls_btn_t) * (size_t)base);
    if (id_button()) all[base] = (ls_btn_t){"IDENTIFY", s_id == ID_RUN ? "listening" : "marker", 'i', s_id == ID_RUN, false};
    const int n = button_count();
    all[n] = ls_opt_button(falls_options());
    if (s_data < 0) all[n+1]=(ls_btn_t){"DISPLAY","",0,false,false};
    if ((r.h==4 || r.h==8) && !ls_tui_compact() && !ls_tui_is_square() && !ls_tui_keyboard_mode()) {
        if (base>1 && all[1].value && !strcmp(all[1].value,"no profile")) all[1].value="NONE";
        ls_btn_bar_radio(sf, r, all, bar_count(), -1, LS_BTN_SLOT_SCREEN,
                         LS_BTN_RADIO_RAISED, r.h/4, NULL);
    } else ls_btn_bar_radio(sf, r, all, bar_count(), -1, LS_BTN_SLOT_SCREEN,
                            LS_BTN_RADIO_RAISED, 0, NULL);
}

/* Current measurement only: no extra history or fabricated spectrum. */
static void signal_meter(tui_surface *sf, tui_rect area, int row, int x, int width, float value)
{
    if(width<=0 || !isfinite(value)) return;
    if(value<0) value=0;
    if(value>1) value=1;
    int filled=(int)(value*width);
    for(int i=0;i<width;i++)
        tui_put_char(sf,area,area.x+x+i,area.y+row,
            i<filled?'#':'.',
            i<filled?TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK):LS_ATTR_DIM);
}

static int draw_wrapped(tui_surface *sf, tui_rect area, int row, const char *text)
{
    char line[96];
    int width = area.w - 2;
    if (width < 1) return row;
    if (width >= (int)sizeof(line)) width = sizeof(line) - 1;
    while (*text && row < area.h) {
        int n = strlen(text);
        if (n > width) {
            n = width;
            while (n > 0 && text[n] != ' ') n--;
            if (!n) n = width;
        }
        memcpy(line, text, n); line[n] = 0;
        tui_put_str(sf,area,area.x+1,area.y+row++,line,LS_ATTR_DIM);
        text += n;
        while (*text == ' ') text++;
    }
    return row;
}

static void draw_data(tui_surface *sf, tui_rect area)
{
    char line[96];
    const data_source_t *source=&data_sources[s_data];
    if(source->field==LS_FIELD_NONE && ls_tui_is_square()) {
        ls_gps_get(&s_gps);
        ls_skyview_draw(sf,area,&s_gps,s_satellite);
        return;
    }
    ls_kv(sf,area,1,"VIEW",source->detail,LS_ATTR_DIM);
    if(source->field==LS_FIELD_NONE) {
        ls_gps_get(&s_gps);
        ls_skyview_draw(sf,tui_rect_make(area.x,area.y+2,area.w,area.h-2),&s_gps,s_satellite);
        return;
    }
    ls_field_sample_t sample;
    ls_field_sample_snapshot(&sample);
    const int64_t now=esp_timer_get_time();
    bool fresh=sample.source==source->field && sample.time_us>0 && now>=sample.time_us && now-sample.time_us<1000000;
    if(!fresh || !sample.radio_valid) {
        const char *provider = source->field == LS_FIELD_CC1101 ? "Run the CC1101 monitor in MIX-RF" :
                               source->field == LS_FIELD_NRF24 ? "Run the nRF24 survey in MIX-RF" :
                               source->field == LS_FIELD_NFC ? "Run the NFC adapter in MIX-RF" :
                               "Start the radio link provider in MIX-RF";
        tui_put_str(sf,area,area.x+1,area.y+3,LS_TEXT(t_scr_falls_no_fresh_receiver_data, "No fresh receiver data"),LS_ATTR_DIM);
        int row = draw_wrapped(sf,area,5,provider);
        draw_wrapped(sf,area,row,LS_TEXT(t_scr_falls_then_return_here_for, "Then return here for passive readings"));
        return;
    }
    ls_kv(sf,area,3,"SOURCE",ls_rsel_name(source->radio),LS_ATTR_DIM);
    if(sample.frequency) snprintf(line,sizeof(line),"%.4f MHz",sample.frequency/1e6);
    else snprintf(line,sizeof(line),"Not reported");
    ls_kv(sf,area,5,"FREQ",line,LS_ATTR_DIM);
    if(sample.signal_valid) snprintf(line,sizeof(line),"%.1f dBm",sample.rssi);
    else snprintf(line,sizeof(line),"Not reported");
    ls_kv(sf,area,6,"SIGNAL",line,LS_ATTR_DIM);
    snprintf(line,sizeof(line),"%lu",(unsigned long)sample.packets);
    ls_kv(sf,area,7,"COUNT",line,LS_ATTR_DIM);
    if(sample.signal_valid && isfinite(sample.rssi)) {
        signal_meter(sf,area,9,2,area.w-4,(sample.rssi+140.0f)/140.0f);
        ls_kv(sf,area,10,"SCALE","-140 | -70 | 0 dBm",LS_ATTR_DIM);
    }
}

static bool key(ls_tk_t k, char ch);
#if LS_TUI_HAS_COMPACT
/* A desk window: a menu bar and one toolbar for what the key row had; the
   waterfall's own display controls stay its group box under the picture. */
static const char *const DESK_MENUS[] = { "Radio", "View" };
static void desk_fill(int which, ls_dui_menu_t *m)
{
    const bool sats = s_data >= 0 && data_sources[s_data].field == LS_FIELD_NONE;
    const bool fm = s_data < 0 && ls_wf_source_get() == LS_WF_SRC_FM;
    if (which == 0) {
        ls_dui_menu_item(m, "Radio...", "R", 'r', 0);
        ls_dui_menu_item(m, "Band...", "N", 'n', s_data >= 0 || ls_wf_preset_count(ls_wf_source_get()) == 0 ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Mode...", "E", 'e', sdr_view() ? 0 : LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Tune...", "T", 't', fm ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Sweep", "W", 'w', (fm && FM.mode == FM_MODE_SCAN ? LS_DUI_CHECK : 0) | (fm ? 0 : LS_DUI_OFF));
        if (sats) {
            ls_dui_menu_rule(m);
            ls_dui_menu_item(m, "Next satellite", "J", 'j', 0);
            ls_dui_menu_item(m, "Previous satellite", "K", 'k', 0);
        }
    } else {
        ls_dui_menu_item(m, "Display options...", "O", 'o', falls_options() ? 0 : LS_DUI_OFF);
    }
}
static const ls_df_app_t DESK = { DESK_MENUS, 2, desk_fill, key, NULL, TUI_CYAN };
static void desk_tools(tui_surface *sf)
{
    const ls_wf_src_t src = ls_wf_source_get();
    const ls_btn_t radio = radio_button();
    char t[48];
    snprintf(t, sizeof(t), "%s %s", radio.label ? radio.label : "RADIO", radio.value ? radio.value : "");
    ls_df_tool(sf, t, 'r', false, radio.dim, TUI_CYAN);
    if (s_data >= 0 && data_sources[s_data].field == LS_FIELD_NONE) {
        ls_df_tool(sf, "Prev satellite", 'k', false, false, TUI_CYAN);
        ls_df_tool(sf, "Next satellite", 'j', false, false, TUI_CYAN);
        return;
    }
    if (s_data >= 0) return;
    snprintf(t, sizeof(t), "BAND %s", ls_wf_preset_current(src));
    ls_df_tool(sf, t, 'n', false, ls_wf_preset_count(src) == 0, TUI_CYAN);
    if (sdr_view()) { snprintf(t, sizeof(t), "MODE %s", mode_face()); ls_df_tool(sf, t, 'e', false, false, TUI_CYAN); }
    if (src == LS_WF_SRC_FM) {
        ls_df_tool(sf, "TUNE MHz", 't', false, false, TUI_YELLOW);
        ls_df_tool(sf, FM.mode == FM_MODE_SCAN ? "SWEEP ON" : "SWEEP OFF", 'w', FM.mode == FM_MODE_SCAN, false, TUI_GREEN);
    }
    ls_df_gap();
    if (falls_options()) ls_df_tool(sf, "Options", 'o', false, false, TUI_CYAN);
}
#endif

/* ------------------------------------------------------ the square face --- */

/* The picture is the page. Dragged, it takes the dial with it; tapped, it
   marks. With nothing to show the bands are listed on one scale of frequency,
   and a tap on one starts the receiver there. */
static ls_sq_falls_t s_falls;
static EXT_RAM_BSS_ATTR ls_rf_panel_t tray;
static tui_rect confirm, s_frequency;

static void draw_confirm(tui_surface *sf, tui_rect area, int row)
{
    const uint32_t at = ls_wf_pending();
    if (!at) return;
    char text[16];
    snprintf(text, sizeof(text), "%u.%06u", (unsigned)(at / 1000000), (unsigned)(at % 1000000));
    confirm = tui_rect_make(area.x + area.w - 16, row, 15, 4);
    ls_sq_key(sf, confirm, "TUNE", text, TUI_GREEN, true);
}
static bool s_wf_on;
static tui_rect s_bands;
static int s_band_first, s_band_rows;
static ls_drag_scroll_t s_band_drag;

static uint32_t sq_step(void)
{
    if (ls_wf_source_get() == LS_WF_SRC_P25) return 12500;
    if (FM.mode == FM_MODE_WFM) return fm_rx_step_at(FM_RX_WFM, FM.freq_hz);
    if (FM.mode == FM_MODE_AM) return fm_rx_step_at(fm_rx_of_demod(fm_hf_get()->demod), FM.freq_hz);
    if (FM.mode == FM_MODE_LISTEN) return fm_rx_step_at(FM_RX_NFM, FM.freq_hz);
    return settings_get_fm_step() ? settings_get_fm_step() : FM.mode == FM_MODE_ACARS ? 25000 : 12500;
}
static uint32_t sq_dial(void)
{
    const ls_wf_src_t src = ls_wf_source_get();
    if (src == LS_WF_SRC_P25) return s_tune_freq_hz;
    return src == LS_WF_SRC_FM && FM.mode != FM_MODE_SCAN ? FM.freq_hz : 0;
}
static ls_wf_src_t sq_band_src(void) { return ls_wf_source_get() == LS_WF_SRC_LORA ? LS_WF_SRC_LORA : LS_WF_SRC_FM; }
static bool sq_gone(void)
{
    const ls_rsel_sdr_state_t s = ls_rsel_sdr_missing(LS_RSEL_WATERFALL);
    return sq_band_src() == LS_WF_SRC_FM && (s == LS_RSEL_SDR_NONE || s == LS_RSEL_SDR_GONE);
}
static bool sq_band_pick(int i)
{
    if (sq_gone()) { open_radio_picker(); return true; }
    const ls_wf_src_t src = sq_band_src();
    if (ls_wf_source_get() != src || ls_wf_source_idle() != LS_WF_IDLE_NONE || ls_wf_idle_reason()) pick(src);
    preset_picked(i);
    return true;
}
/* The bands, each a line on a scale from 25 MHz to 3 GHz, an octave a step. */
static void sq_bands(tui_surface *sf, tui_rect r, const char *state, bool bad)
{
    const ls_wf_src_t src = sq_band_src();
    const int n = ls_wf_preset_count(src);
    s_band_rows = (r.h - 1) / 2;
    s_bands = r;
    ls_drag_scroll(&s_band_drag, r, 2, &s_band_first, n, s_band_rows);
    if (s_band_first > n - s_band_rows) s_band_first = n > s_band_rows ? n - s_band_rows : 0;
    char t[48];
    tui_hline(sf, r, r.x, r.y, r.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
    snprintf(t, sizeof(t), " %d %s ", n, ls_tr("BANDS"));
    tui_put_str(sf, r, r.x + 1, r.y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    snprintf(t, sizeof(t), " %.30s ", state);
    tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), r.y, t, TUI_ATTR((bad ? TUI_RED : TUI_YELLOW) | TUI_BRIGHT, TUI_BLACK));
    const char *now = ls_wf_preset_current(src);
    for (int k = 0; k < s_band_rows && s_band_first + k < n; k++) {
        const int i = s_band_first + k, y = r.y + 1 + 2 * k;
        static const uint8_t HUE[5] = { TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA, TUI_BLUE };
        double lo = 0, hi = 0;
        const char *d = ls_wf_preset_detail(src, i);
        const int got = sscanf(d, "%lf-%lf", &lo, &hi);
        if (got < 2) hi = lo;
        const int oct = lo > 0 ? (int)log2(lo / 25.0) : 0;
        const uint8_t hue = HUE[oct < 0 ? 0 : oct % 5];
        const char *name = ls_wf_preset_label(src, i);
        const bool on = !strcmp(name, now);
        tui_put_str(sf, r, r.x + 1, y, name, TUI_ATTR(on ? TUI_BLACK : hue | TUI_BRIGHT, on ? hue | TUI_BRIGHT : TUI_BLACK));
        snprintf(t, sizeof(t), strstr(d, "MHz") ? "%s" : "%s MHz", d);
#if LS_HAS_SLIDES
        if (src == LS_WF_SRC_LORA && ls_wf_source_w16() && hi > lo)       /* how long the W16 takes over it */
            snprintf(t + strlen(t), sizeof(t) - strlen(t), " %2lu s", (unsigned long)(w16_spec_pass_ms((uint32_t)((hi - lo) * 1e6)) + 500) / 1000);
#endif
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        const int half = 2 * (r.w - 2);
        int a = lo > 25 ? (int)(log2(lo / 25.0) / log2(120.0) * half) : 0, b = hi > 25 ? (int)(log2(hi / 25.0) / log2(120.0) * half) : 0;
        if (a > half - 1) a = half - 1;
        if (b > half - 1) b = half - 1;
        for (int c = 0; c < r.w - 2; c++) {
            uint8_t bits = 0;
            for (int h = 0; h < 2; h++) if (2 * c + h >= a && 2 * c + h <= b) bits |= ls_braille_dot(1, h) | ls_braille_dot(2, h);
            if (bits) ls_braille_put(sf, r, r.x + 1 + c, y + 1, (int16_t)(0x2800 | bits), TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        }
    }
}

/* Nothing runs yet. The RADIO key names the receiver chosen last, so this
   says what that one is doing and does not claim that none was chosen. */
static const char *not_started(void)
{
    static char t[40];
    snprintf(t, sizeof(t), "%s is not started", radio_name());
    return t;
}

static void sq_idle(tui_surface *sf, tui_rect a, const char *state)
{
    const ls_rsel_sdr_state_t sdr = ls_rsel_sdr_missing(LS_RSEL_WATERFALL);
    const ls_wf_idle_t idle = ls_wf_source_idle();
    const bool gone = sq_gone(), bad = gone || idle == LS_WF_IDLE_BUSY || idle == LS_WF_IDLE_FAILED;
    s_radio_key = tui_rect_make(a.x + 1, a.y + a.h - 5, a.w - 2, 5);
    ls_sq_key(sf, s_radio_key, "PICK RADIO", gone ? "RTL-SDR, HackRF or a LoRa radio" : radio_name(), TUI_GREEN, true);
    sq_bands(sf, tui_rect_make(a.x, a.y, a.w, a.h - 5), gone ? sdr == LS_RSEL_SDR_GONE ? "RTL-SDR dropped off" : "no RTL-SDR" : state, bad);
}

static void falls_tray(void)
{
    const ls_wf_src_t src=ls_wf_source_get();
    if (src==LS_WF_SRC_FM) ls_rf_receiver(&tray,true);
    else if (src==LS_WF_SRC_P25) {
        char value[12];
        ls_rf_gain(&tray,LS_RSEL_P25);
        snprintf(value,sizeof(value),"%d%%",audio_volume_get());
        ls_rf_add(&tray,'V',"VOLUME",value,TUI_GREEN,false,true);
    } else if (src==LS_WF_SRC_LORA && ls_wf_owns_iq()) ls_rf_gain(&tray,LS_RSEL_WATERFALL);
    ls_rf_add(&tray,'A',"RADIO",radio_name(),TUI_CYAN,false,false);
    if (src!=LS_WF_SRC_FM) {
        if (ls_wf_preset_count(src)) ls_rf_add(&tray,'N',"BAND",band_value(src,8),TUI_CYAN,false,false);
        ls_rf_add(&tray,'E',"MODE",mode_face(),TUI_CYAN,false,false);
    } else ls_rf_add(&tray,'W',"SWEEP",FM.mode==FM_MODE_SCAN?"stop":"start",TUI_GREEN,FM.mode==FM_MODE_SCAN,false);
    ls_rf_add(&tray,'S',"SAVE","FREQS",TUI_YELLOW,false,false);
    if (id_button()) ls_rf_add(&tray,'I',"IDENTIFY","mark",TUI_GREEN,false,false);
    ls_rf_add(&tray,'O',"OPTIONS","FALLS",TUI_WHITE,false,false);
    ls_rf_display(&tray);
}

static void falls_adjust(char id,int dir)
{
    switch (id) {
    case 'A': open_radio_picker(); break;
    case 'N': open_preset_picker(); break;
    case 'E': open_mode_picker(); break;
    case 'D': tune_fm(); break;
    case 'S': keep_marker(); break;
    case 'I': identify(); break;
    case 'O': ls_opt_open(falls_options()); break;
    case 'W': ls_wf_fm_sweep(FM.mode!=FM_MODE_SCAN); break;
    default: ls_rf_adjust(id,dir); break;
    }
}

/* The picture under the finger: the dial, a LoRa sweep's own band, or with no
   dial the next band; a data view goes to the next satellite. */
static bool swipe(int dx, int dy, int col, int row)
{
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    if(wide_active)return true;
#endif

    if (!ls_tui_is_square() || !dx) return false;
    (void)dy;
    if (s_data >= 0) return key(LS_TK_CHAR, dx < 0 ? 'j' : 'k');
    if (!tui_rect_contains(s_falls.plot, col, row)) return false;
    return true;
}

static void draw_inner(tui_surface *sf, tui_rect area)
{
#if LS_TUI_HAS_COMPACT
    const bool desk = ls_dui_desk() && area.w >= 50 && area.h >= 16;
#endif
    snprintf(s_hint, sizeof(s_hint), "%s", s_data >= 0 ?
             (data_sources[s_data].field == LS_FIELD_NONE ? "R radio  J next sat  K prev sat" : "R radio") :
             ls_wf_source_get() == LS_WF_SRC_FM ? "R radio  E mode  T tune  N band  W sweep  X keep  O options" :
             sdr_view() ? "R radio  E mode  N band  X keep  O options" : "R radio  N band  X keep  O options");
    id_task();
    if (s_data < 0 && !(s_id == ID_RUN && s_id_direct)) ls_wf_source_pump();
    if (s_id == ID_DONE || s_id == ID_FAIL) {
        if (esp_timer_get_time() - s_id_at > 20000000) s_id = ID_IDLE;     /* the card goes after 20 s */
    }

    /* The waterfall is the screen: its keys stay at the height of the
       control rows under it rather than the house height. */
    tui_rect body;
#if LS_TUI_HAS_COMPACT
    if (desk) {
        body = ls_df_begin(sf, area, &DESK, true);
        desk_tools(sf);
        body = tui_rect_make(body.x + 1, body.y, body.w - 2, body.h);
    } else
#endif
    {
    int want = ls_tui_is_square() ? ls_btn_raised_height(area, bar_count()) : ls_btn_raised_height_shown(area, bar_count());
    if (want > 4 && !ls_tui_compact()) want = ls_tui_is_wide() && ls_tui_keyboard_mode() ? 3 : 4;
    if (want==4 && !ls_tui_is_square() && !ls_tui_compact() && bar_count()*14>area.w) want=8;
    tui_rect keys=tui_rect_make(area.x,area.y,area.w,want);
    draw_buttons(sf,keys);
    body = tui_rect_make(area.x, area.y + want, area.w, area.h - want);
    }

    if (ls_tui_is_square() && s_flash_ttl > 0) s_flash_ttl--;     /* said over the picture, which keeps its size */
    else if (s_flash[0] && s_flash_ttl > 0) {
        s_flash_ttl--;
        tui_put_str(sf, body, body.x + 1, body.y, s_flash, LS_ATTR_DIM);
        body = tui_rect_make(body.x, body.y + 1, body.w, body.h - 1);
    } else {
        s_flash[0] = 0;
    }

    if(s_data>=0 && ls_tui_is_square()) {
        const bool sats = data_sources[s_data].field == LS_FIELD_NONE;
        static char count[12];
        int n = 0;
        ls_sq_key_t *k = s_falls.k;
        snprintf(count, sizeof(count), "%d heard", s_gps.sat_count);
        if (sats) k[n++] = (ls_sq_key_t){ "<", TUI_CYAN, false, 'k', count };
        k[n++] = (ls_sq_key_t){ "RADIO", TUI_GREEN, false, 'r', radio_name() };
        if (sats) k[n++] = (ls_sq_key_t){ ">", TUI_CYAN, false, 'j', count };
        s_falls.n = n;
        s_falls.bar = tui_rect_make(body.x, body.y + body.h - LS_SQ_KEY_H, body.w, LS_SQ_KEY_H);
        ls_sq_keys_draw(sf, s_falls.bar, k, n);
        body.h -= LS_SQ_KEY_H;
        draw_data(sf, body);
        return;
    }
    if(s_data>=0) { draw_data(sf,body); return; }

    const char *why = ls_wf_idle_reason();
    if (ls_wf_source_get() == LS_WF_SRC_P25 && in_use() == LS_RSEL_LORA &&
        !P25.lr_iq_active) {
        if (!ls_tui_is_square() && !ls_tui_compact()) {
            body = ls_wf_draw_falls(sf, body, NULL);
            s_wf_on = true;
        }
        ls_panel_notice(sf, body, "P25 / LR2021",
                        "LR IQ acquiring", LS_TEXT(t_scr_falls_waiting_for_the_iq, "waiting for the IQ stream"));
        id_draw(sf, body);
        return;
    }
    if (ls_wf_source_idle() == LS_WF_IDLE_CHIP_FAILED) {
        const int w = body.w < 36 ? body.w : 36;
        const int h = body.h < 10 ? body.h : 10;
        tui_rect panel = tui_rect_make(body.x + (body.w - w) / 2, body.y + (body.h - h) / 2, w, h);
        tui_rect button = tui_rect_make(panel.x, panel.y + h - 4, w, 4);
        panel.h -= 4;
        ls_panel_notice(sf, panel, "LR2021", ls_wf_source_idle_reason(), NULL);
        const ls_btn_t retry = { "RETRY", "on-chip FFT", 0, true, false };
        ls_btn_bar_radio(sf, button, &retry, 1, 0, 1,
                         LS_BTN_RADIO_RAISED, 0, NULL);
        s_retry_visible = true;
        return;
    }
    /* Keep HOLD reachable while the shared display is paused. */
    ls_wf_idle_t status_kind = ls_wf_source_idle();
    if ((why || status_kind == LS_WF_IDLE_BUSY || status_kind == LS_WF_IDLE_FAILED ||
         status_kind == LS_WF_IDLE_STARTING) && !ls_wf_cfg()->paused) {
        const char *progress = ls_wf_source_progress();
        const char *status = status_kind == LS_WF_IDLE_NONE ? not_started() : ls_wf_source_idle_reason();
        bool missing = false;
        if (status_kind == LS_WF_IDLE_NONE && !ls_tui_is_square()) {
            ls_rsel_hw_t hw;
            ls_rsel_hw(&hw);
            missing = !hw.present[LS_RSEL_SDR_RTL] && !hw.present[LS_RSEL_SDR_HACKRF] &&
                      !hw.present[LS_RSEL_LORA] && !ls_wf_source_w16();
            if (missing) status = "No receiver detected";
        }
        if (ls_tui_is_square()) {
            sq_idle(sf, body, progress ? progress : status ? status : why ? why : "waiting");
            id_draw(sf, body);
            return;
        }
        if (!ls_tui_compact()) {
            body = ls_wf_draw_falls(sf, body, NULL);
            s_wf_on = true;
        }
        ls_panel_notice(sf, body, "WATERFALL", progress ? progress : status ? status : why,
                        missing ? "Plug in an SDR or tap RADIO" :
                        ls_wf_source_idle() == LS_WF_IDLE_NONE ? "Tap RADIO to start it or another" :
                        ls_wf_source_idle() == LS_WF_IDLE_BUSY ? "Stop owner or change RADIO" :
                        ls_wf_source_idle() == LS_WF_IDLE_FAILED ? "Choose another RADIO or retry" :
                        "Wait, or tap RADIO to change");
        id_draw(sf, body);
        return;
    }

    const uint32_t dial = sq_dial();
    if (!ls_tui_compact()) ls_wf_scope(dial, dial ? sq_step() : 1250, tray.boundary);
    const ls_wf_src_t source = ls_wf_source_get();
    const ls_wf_header_t header = {
        .dial_hz = dial, .mode = mode_face(), .level_pct = -1,
        .dial_hit = source == LS_WF_SRC_FM || source == LS_WF_SRC_P25 ? &s_frequency : NULL,
    };
    if (ls_tui_is_square()) {
        body.h-=LS_SQ_KEY_H;
        s_falls.plot = ls_wf_draw_live(sf, body, &header, true);
        ls_sq_scope_keys(&s_falls,sf,tui_rect_make(body.x,body.y+body.h,body.w,LS_SQ_KEY_H),NULL,0);
    }
    else if (ls_tui_compact()) ls_wf_draw_header(sf, body, &header);
    else s_falls.plot = ls_wf_draw_falls_header(sf, body, &header);
    if (!ls_tui_compact() && s_falls.plot.h >= 4)
        draw_confirm(sf, body, s_falls.plot.y);
    s_wf_on = true;
    id_draw(sf, body);
}

static void draw(tui_surface *sf, tui_rect area)
{
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
#if defined(LSSIM_AIR)
    if(!wide_active && getenv("LSSIM_C6_WIDE"))wide_choose(1);
#endif
    if(wide_active){wide_draw(sf,area);return;}
#endif

    s_retry_visible = false;
    s_radio_key.h = s_bands.h = 0;
    s_wf_on = false;
    /* The previous plot still anchors an in-progress drag in sq_falls(). */
    s_falls.bar.h = 0;
    confirm.h = s_frequency.h = 0;
    int split=ls_wf_cfg()->split_pct;
    int limit=ls_tui_is_square() ? (split>25 ? 4 : 8) : ls_tui_is_wide() ? (split>50 ? 4 : 8)
              : split<=25 ? 24 : split<=50 ? 20 : 12;
    if (ls_wf_source_get()!=LS_WF_SRC_FM && limit>16)
        limit = id_button() && ls_wf_preset_count(ls_wf_source_get()) && sdr_view() ? 20 : 16;
    ls_rf_begin(&tray,area,s_data<0,limit);
    tui_rect face=area;
    tui_rect hole;
    if (tray.enabled && ls_tui_cutout(&hole) && !ls_tui_is_wide() && hole.y+hole.h>face.y) {
        face.h-=hole.y+hole.h-face.y;
        face.y=hole.y+hole.h;
    }
    if (tray.enabled) face.h--;
    draw_inner(sf, face);
    if (tray.enabled) {
        if (tray.depth) falls_tray();
        ls_rf_draw(&tray,sf,area,falls_adjust);
        if (!ls_tui_is_square() && (!tray.open || tray.moving) && s_wf_on && !ls_picker_active()) {
            const char *note = ls_rf_note();
            if (note && (int)strlen(note) + 8 < area.w / 2)
                tui_put_str(sf,area,area.x+area.w-1-(int)strlen(note),tray.top,note,TUI_ATTR(TUI_CYAN,TUI_BLACK));
        }
    }
    if (!s_wf_on) s_falls.plot.h = 0;
    if (ls_tui_is_square() && s_flash[0] && s_flash_ttl > 0) {
        char t[72];
        snprintf(t, sizeof(t), " %s ", s_flash);
        tui_put_str(sf, area, area.x + 1, area.y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && area.w >= 50 && area.h >= 16) ls_df_end(sf);
#endif
}

static bool key(ls_tk_t k, char ch)
{
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    if(wide_active)return wide_key(k,ch);
#endif

    if (ls_rf_key(&tray,k,ch,falls_adjust)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, ch)) return true;
#endif
    if (s_retry_visible && k == LS_TK_ENTER) {
        if (ls_wf_source_start(LS_WF_SRC_LORA)) s_retry_visible = false;
        else open_radio_picker();
        return true;
    }
    if(s_data>=0 && data_sources[s_data].field==LS_FIELD_NONE && k==LS_TK_CHAR &&
       (ch=='j' || ch=='J' || ch=='k' || ch=='K')) {
        int n=s_gps.sat_count;
        if(n>LS_GPS_MAX_SATS)n=LS_GPS_MAX_SATS;
        if(n) s_satellite=(s_satellite+(ch=='j'||ch=='J'?1:n-1))%n;
        return true;
    }
    if (k == LS_TK_CHAR && s_data < 0 && (ch == 'i' || ch == 'I')) { identify(); return true; }
    if (k == LS_TK_CHAR && s_data < 0 && (ch == 'x' || ch == 'X')) { keep_marker(); return true; }
    if (k == LS_TK_CHAR && s_data < 0 && (ch == 'e' || ch == 'E')) { open_mode_picker(); return true; }
    if (k == LS_TK_CHAR && s_data<0 && ls_wf_source_get() == LS_WF_SRC_FM) {
        if (ch == 'w' || ch == 'W') {
            ls_wf_fm_sweep(FM.mode != FM_MODE_SCAN);
            return true;
        }
    }
    if (k == LS_TK_CHAR && (ch == 't' || ch == 'T') &&
        s_data<0 && ls_wf_source_get() == LS_WF_SRC_FM) {
        tune_fm();
        return true;
    }
    /* The source selector is this screen's, not the widget's: the widget
       draws whatever it is given and has no opinion about radios. R as in
       every app, and V. */
    if (k == LS_TK_CHAR && (ch == 'r' || ch == 'R' || ch == 'v' || ch == 'V')) {
        open_radio_picker();
        return true;
    }
    /* O before the waterfall, whose strip has no O of its own. */
    if (k == LS_TK_CHAR && ls_opt_key(falls_options(), ch)) return true;
    /* N for the band list. Not B, which the waterfall already uses
       to hide its own buttons, and not P, which is its palette. */
    if (k == LS_TK_CHAR && (ch == 'n' || ch == 'N')) {
        if(s_data>=0) return false;
        open_preset_picker();
        return true;
    }
    if (k == LS_TK_CHAR && (ch == 'u' || ch == 'U')) ch = 'i';
    return s_data < 0 && ls_wf_key(k, ch);
}

static bool touch(int col, int row)
{
#if CONFIG_LS_C6_SDR || defined(LSSIM_AIR)
    if(wide_active)return wide_touch(col,row);
#endif

    if (row<tray.top && tui_rect_contains(confirm,col,row)) return ls_wf_key(LS_TK_CHAR,'y');
    if (ls_rf_touch(&tray,col,row,falls_adjust)) return true;
    if (tui_rect_contains(confirm,col,row)) return ls_wf_key(LS_TK_CHAR,'y');
    if (tui_rect_contains(s_frequency, col, row)) {
        if (ls_wf_source_get() == LS_WF_SRC_P25) {
            const ls_quick_t tune = {.kind = LS_QUICK_ACTION, .action = "p25.tune"};
            ls_quick_fire(&tune, ls_quick_grant_builtin());
        } else tune_fm();
        return true;
    }
    if (s_retry_visible && ls_btn_hit_slot(col, row, 1) == 0) return key(LS_TK_ENTER, 0);
    if ((s_id == ID_DONE || s_id == ID_FAIL) && s_id_card.h > 0 && tui_rect_contains(s_id_card, col, row)) { s_id = ID_IDLE; return true; }
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK)) {
        if (ls_df_touch(col, row)) return true;
        return s_wf_on && ls_wf_touch(col, row);
    }
#endif
    if (s_radio_key.h > 0 && tui_rect_contains(s_radio_key, col, row)) { open_radio_picker(); return true; }
    if (ls_tui_is_square() && row < LS_DECK_ROW) {
        if (s_bands.h > 0 && tui_rect_contains(s_bands, col, row)) {
            const int k = (row - s_bands.y - 1) / 2;
            if (ls_drag_scroll_tap_is_lift(&s_band_drag) || row == s_bands.y || k >= s_band_rows) return true;
            if (s_band_first + k < ls_wf_preset_count(sq_band_src())) return sq_band_pick(s_band_first + k);
            return true;
        }
        const char id = s_radio_key.h <= 0 ? ls_sq_falls_hit(&s_falls, col, row) : 0;
        if (id) return key(LS_TK_CHAR, id);
    }
    int i = ls_btn_hit(col, row);
    if (i >= 0 && id_button() && i == base_count()) { identify(); return true; }
    if (i >= 0 && i < base_count()) {
        if (s_data >= 0 && data_sources[s_data].field == LS_FIELD_NONE)
            return key(LS_TK_CHAR, "rkj"[i]);
        return key(LS_TK_CHAR, "rnetw"[i]);
    }
    if (s_data < 0 && i == button_count()+1) { ls_opt_open(ls_wf_options()); return true; }
    if (i >= 0 && i == button_count()) { ls_opt_open(falls_options()); return true; }
    return s_wf_on && ls_wf_touch(col, row);
}

const ls_tui_screen_t ls_scr_falls = {
    /* No `radio`, deliberately. This screen is a view of whatever
       receiver is already running, not a receiver of its own. Starting one
       here would mean that opening the waterfall silently tunes and un-mutes
       a radio nobody asked to start - and on a handheld with a speaker that
       is a surprise worth avoiding. It says so instead, and says which
       screen to open. */
    .name = "FALLS",
    .hint = s_hint,
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
};

/* Before the module leaves memory (ls_mod.c). */
bool ls_falls_release(void);
bool ls_falls_release(void) { ls_rsel_track(LS_RSEL_WATERFALL, NULL); return true; }
