/* FALLS: the waterfall as a tool in its own right.

   One order for every radio. The page has the picture and four keys: RADIO,
   FREQ, VIEW and RANGE. The tray has what they do not (gain, step, look,
   save), and OPTIONS what neither has. ls_falls_controls lists all three, and
   a host test fails when one function is in two of them. */

#include "audio/audio_out.h"
#include "../../ls_tui_screen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../ls_tui_ui.h"
#include "../../ls_key_face.h"
#include "../../ls_deskframe.h"
#include "../../ls_waterfall.h"
#include "../../ls_wf_source.h"
#include "w16_spec.h"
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
#include "lr_wf_session.h"
#include "ls_sigid_live.h"
#include "../../ls_freqs.h"
#include "../../ls_square_tune.h"
#include "../../ls_i18n.h"
#include "../../ls_keyboard.h"
#include "lakeshark_backend.h"
#include "../../ls_rf_panel.h"
#include "apps/fm/fm_hf.h"
#include "settings.h"
#include "../../ls_c6_source.h"
#include "../../ls_rtl_run.h"
#include "../../ls_c6_wf.h"
#include "../../ls_falls_range.h"
#include "../../ls_tune_to.h"

/* The SDRs, the LoRa chip and the C6 draw a spectrum; the other radios have
   passive data views. */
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
static bool s_wf_on;
static EXT_RAM_BSS_ATTR ls_gps_state_t s_gps;
/* The SDR last chosen here, for the button while no receiver holds one. */
static ls_rsel_radio_t s_sdr = LS_RSEL_SDR_RTL;

static int data_of(ls_rsel_radio_t r)
{
    for (int i = 0; i < DATA_COUNT; i++) if (data_sources[i].radio == r) return i;
    return -1;
}

/* What was on when the screen was left, for BACK from an app that a mark
   was opened in. */
static struct { ls_wf_src_t src; ls_wf_view_t view; uint32_t lo, hi; int data; } s_left;

static bool c6(void) { return s_data < 0 && ls_wf_source_get() == LS_WF_SRC_C6; }

/* A receiver FALLS lent no dongle to runs where its own setting says, also before the first samples. */
static bool on_lora(ls_rsel_job_t job, const char *who, bool streams)
{
    return streams || (!ls_wf_source_sdr_lent() && ls_rsel_sdr_held_by(who) == LS_RSEL_NONE && ls_rsel_effective(job) == LS_RSEL_LORA);
}

/* What the screen is showing, as a radio: a data view's radio, the LoRa
   chip, or the SDR a receiver holds. The C6 is not one of the list's. */
static ls_rsel_radio_t in_use(void)
{
    if (s_data >= 0) return data_sources[s_data].radio;
    switch (ls_wf_source_get()) {
    case LS_WF_SRC_C6:   return LS_RSEL_NONE;
    case LS_WF_SRC_LORA: return LS_RSEL_LORA;
    case LS_WF_SRC_P25:  return on_lora(LS_RSEL_P25, "p25", P25.lr_iq_active) ? LS_RSEL_LORA : s_sdr;
    case LS_WF_SRC_FM:   return on_lora(LS_RSEL_FM, "fm", FM.lr_iq_active) ? LS_RSEL_LORA : s_sdr;
    default: break;
    }
    ls_rsel_radio_t r = ls_rsel_sdr_held_by("fm");
    if (r == LS_RSEL_NONE) r = ls_rsel_sdr_held_by("p25");
    return r != LS_RSEL_NONE ? r : s_sdr;
}
static ls_rsel_radio_t rsel_in_use(void)
{
    const ls_rsel_radio_t r = in_use();
    return r == LS_RSEL_NONE ? ls_rsel_saved(LS_RSEL_WATERFALL) : r;
}
static bool w16(void) { return s_data < 0 && ls_wf_source_get() == LS_WF_SRC_LORA && ls_wf_source_w16(); }
static const char *radio_name(void) { return c6() ? "C6" : w16() ? "W16" : ls_rsel_name(in_use()); }

static bool show_data(int data)
{
    if (!ls_field_start() || !ls_field_source(data_sources[data].field)) return false;
    ls_wf_source_release();
    ls_field_watch(true);
    s_data = data; s_satellite = 0;
    return true;
}

/* A word on the reading line; the picture keeps its size. */
static char s_flash[80];
static int  s_flash_ttl;                 /* frames */
static void flash(const char *s) { snprintf(s_flash, sizeof(s_flash), "%s", s); s_flash_ttl = 120; }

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
    case LS_RSEL_LORA: return lr_wf_available() ? LS_TM_RADIO_LR2021 : 0;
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
    snprintf(t, sizeof(t), "%s pack, %u signatures%s%s", res->custom_pack ? "card" : "built-in", res->pack_rows,
             res->context.cc[0] ? ", " : "", res->context.cc);
    tui_put_str(sf, in, in.x + 1, in.y + 7, t, LS_ATTR_DIM);
}

/* ------------------------------------------------------ which radio, how --- */

static const fm_mode_t MODES[] = {
    FM_MODE_LISTEN, FM_MODE_WFM, FM_MODE_AM, FM_MODE_POCSAG, FM_MODE_FLEX, FM_MODE_ACARS,
};
#define MODE_COUNT ((int)(sizeof(MODES) / sizeof(MODES[0])))

static bool pick_on(ls_wf_src_t src, ls_rsel_radio_t sdr)
{
    ls_wf_source_sdr(src == LS_WF_SRC_FM || src == LS_WF_SRC_P25 ? sdr : LS_RSEL_NONE);
    const char *no = ls_wf_source_blocked(src);
    char t[80];
    if (no || !ls_wf_source_start(src)) {
        snprintf(t, sizeof(t), "%s: %s", ls_wf_source_label(src), no ? no : LS_TEXT(t_scr_falls_source_could_not_start, "Source could not start"));
        flash(t);
        return false;
    }
    id_close();
    if (s_data >= 0) ls_field_watch(false);
    s_data = -1;
    return true;
}

static bool pick(ls_wf_src_t src) { return pick_on(src, s_sdr); }

static ls_rsel_job_t fm_job_of(fm_mode_t m)
{
    return m == FM_MODE_POCSAG || m == FM_MODE_FLEX ? LS_RSEL_PAGER : m == FM_MODE_ACARS ? LS_RSEL_ACARS : LS_RSEL_FM;
}

static void set_mode(int i)
{
    ls_args_t args = {.n = 1};
    args.v[0].kind = LS_VAL_TEXT;
    args.v[0].s = fm_mode_command_name(MODES[i]);
    ls_val_t result;
    ls_action_call("fm.submode", &args, &result, ls_quick_grant_builtin());
}

/* MODE changes what the radio in use listens as. It never changes the radio:
   a mode this one cannot do is refused with the reason. */
static void mode_picked(int i)
{
    if (i < 0 || i > MODE_COUNT) return;
    const ls_wf_src_t now = ls_wf_source_get(), want = i == MODE_COUNT ? LS_WF_SRC_P25 : LS_WF_SRC_FM;
    const ls_rsel_job_t job = want == LS_WF_SRC_P25 ? LS_RSEL_P25 : fm_job_of(MODES[i]);
    const ls_rsel_radio_t radio = in_use();
    const char *no = ls_rsel_cant(job, radio);
    if (no) {
        char t[80];
        snprintf(t, sizeof(t), "%s: %s", ls_rsel_name(radio), no);
        flash(t);
        return;
    }
    /* On the LoRa chip's I/Q the next receiver stays there, by its own choice: that is no dongle to lend. */
    if (now != want && radio == LS_RSEL_LORA && ls_rsel_effective(job) != LS_RSEL_LORA) ls_rsel_set(job, LS_RSEL_LORA);
    if (now != want && !pick_on(want, radio == LS_RSEL_LORA ? LS_RSEL_NONE : s_sdr)) return;
    if (want == LS_WF_SRC_FM) { set_mode(i); ls_wf_source_listen(); }
}

static const char *mode_face(void)
{
    switch (ls_wf_source_get()) {
    case LS_WF_SRC_FM:  return fm_mode_label(FM.mode);
    case LS_WF_SRC_P25: return "P25";
    default:            return "";
    }
}

static void open_mode_picker(void)
{
    const ls_wf_src_t src = ls_wf_source_get();
    /* With nothing running it chooses what to start; it never takes over a LoRa chip or the C6. */
    if (s_data >= 0 || src == LS_WF_SRC_LORA || src == LS_WF_SRC_C6) return;
    ls_picker_open("RECEIVER MODE", mode_picked);
    for (int i = 0; i < MODE_COUNT; ++i)
        ls_picker_add(fm_mode_label(MODES[i]), src == LS_WF_SRC_FM && FM.mode == MODES[i] ? "selected" : "");
    ls_picker_add("P25", src == LS_WF_SRC_P25 ? "selected" : "");
}

/* P25 when it is already on this dongle, otherwise FM. */
static void pick_sdr(ls_rsel_radio_t radio)
{
    const ls_wf_src_t src = ls_rsel_sdr_held_by("p25") == radio ? LS_WF_SRC_P25 : LS_WF_SRC_FM;
    s_sdr = radio;
    pick(src);
}

static void picked(ls_rsel_radio_t radio)
{
    if (radio == LS_RSEL_SDR_RTL || radio == LS_RSEL_SDR_HACKRF) { pick_sdr(radio); return; }
    if (radio == LS_RSEL_LORA) { pick(LS_WF_SRC_LORA); return; }
    const int data = data_of(radio);
    if (data < 0) return;
    if (!show_data(data)) {
        ls_rsel_set(LS_RSEL_WATERFALL, rsel_in_use());
        flash(LS_TEXT(t_scr_falls_stop_recording_before_changing, "Stop recording before changing its source"));
    }
}

/* The C6 is the Wi-Fi and Bluetooth radio, so it is asked for once a visit. */
static bool s_c6_agreed;
static void c6_answer(int row)
{
    if (row != 0) return;
    s_c6_agreed = true;
    pick(LS_WF_SRC_C6);
}
static void c6_picked(int row)
{
    if (row) return;
    if (s_c6_agreed) { c6_answer(0); return; }
    ls_picker_open("PAUSE WI-FI AND BLUETOOTH?", c6_answer);
    ls_picker_add("PAUSE", "and listen");
    ls_picker_add("CANCEL", "keep on");
}

static void open_radio_picker(void)
{
    static const ls_rsel_extra_t extra = {"C6", "2.4 GHz"};
    ls_rsel_open_with(LS_RSEL_WATERFALL, picked, &extra, ls_c6_source_fitted() ? 1 : 0, c6_picked);
}

/* ------------------------------------------------- LIVE, SWEEP and where --- */

/* A spectrum source to work on: the one shown, or the radio RADIO names,
   started because the user asked for a frequency. */
static ls_wf_src_t source(void)
{
    if (s_data >= 0) return LS_WF_SRC_AUTO;
    if (ls_wf_source_get() == LS_WF_SRC_AUTO) pick_sdr(s_sdr);
    return ls_wf_source_get();
}

static uint32_t live_span(ls_wf_src_t src)
{
    uint32_t lo = 0, hi = 0, s[12];
    ls_wf_source_remembered(src, LS_WF_VIEW_LIVE, &lo, &hi);
    if (hi > lo) return hi - lo;
    return ls_wf_source_live_spans(src, s, 12) ? s[0] : 0;
}

static bool set_view(ls_wf_src_t src, ls_wf_view_t view, uint32_t lo, uint32_t hi)
{
    const char *why = NULL;
    if (!ls_wf_source_set_view(src, view, lo, hi, &why)) { flash(why ? why : "This radio refused"); return false; }
    id_close();
    s_flash_ttl = 0;
    if (ls_wf_cfg()->paused) { ls_wf_cfg_t c = *ls_wf_cfg(); c.paused = false; ls_wf_cfg_set(&c); }
    return true;
}

static void unmark(void) { ls_wf_scope_drop(); }

static bool go_live(uint32_t hz)
{
    const ls_wf_src_t src = source();
    if (src == LS_WF_SRC_AUTO) return false;
    uint32_t span = live_span(src);
    ls_wf_view_t view = LS_WF_VIEW_LIVE;
    if (w16()) {                         /* it only sweeps: the same width, around that */
        uint32_t lo, hi;
        ls_wf_source_get_view(src, NULL, &lo, &hi);
        span = hi - lo;
        view = LS_WF_VIEW_SWEEP;
    }
    const uint32_t half = span / 2;
    if (!span || hz < half) { flash("Too low for this span"); return false; }
    if (!set_view(src, view, hz - half, hz - half + span)) return false;
    unmark();
    return true;
}
static void here(uint32_t hz) { go_live(hz); }

/* The strongest column of the newest row, when it stands out of the rest. */
static uint32_t strongest(void)
{
    static EXT_RAM_BSS_ATTR float b[LS_WF_BINS_MAX];
    uint32_t c = 0, span = 0;
    int n = LS_WF_BINS_MAX;
    while (n > 15 && !ls_wf_newest(b, n, &c, &span, NULL)) n--;
    if (n <= 15) return 0;
    int at = 0;
    float sum = 0;
    for (int i = 0; i < n; i++) { sum += b[i]; if (b[i] > b[at]) at = i; }
    if (b[at] < sum / n + .15f) return 0;
    return c - span / 2 + (uint32_t)((uint64_t)span * (2 * at + 1) / (2 * n));
}

static ls_wf_view_t view_now(uint32_t *lo, uint32_t *hi)
{
    ls_wf_view_t v = LS_WF_VIEW_LIVE;
    ls_wf_source_get_view(ls_wf_source_get(), &v, lo, hi);
    return v;
}

static bool band_at(ls_wf_src_t src, int i, uint32_t *lo, uint32_t *hi)
{
    double a = 0, b = 0;
    if (sscanf(ls_wf_preset_detail(src, i), "%lf-%lf", &a, &b) != 2 || b <= a) return false;
    /* Not lround: a long is 32 bits with a sign here, and 2.4 GHz came out as 0. */
    *lo = (uint32_t)(a * 1e6 + 0.5);
    *hi = (uint32_t)(b * 1e6 + 0.5);
    return true;
}

static void toggle_view(void)
{
    const ls_wf_src_t src = source();
    uint32_t lo = 0, hi = 0;
    if (src == LS_WF_SRC_AUTO) return;
    if (view_now(&lo, &hi) == LS_WF_VIEW_LIVE) {
        ls_wf_source_remembered(src, LS_WF_VIEW_SWEEP, &lo, &hi);
        if (src == LS_WF_SRC_C6 && hi <= lo) { lo = LS_C6_WF_LO; hi = LS_C6_WF_HI; }
        for (int i = 0; hi <= lo && i < ls_wf_preset_count(src); i++) if (!band_at(src, i, &lo, &hi)) lo = hi = 0;
        if (src == LS_WF_SRC_P25) { flash("P25 listens to one channel at a time"); return; }
        if (set_view(src, LS_WF_VIEW_SWEEP, lo, hi)) unmark();
        return;
    }
    if (w16()) { flash("The W16 only sweeps"); return; }
    uint32_t hz = ls_wf_pending();
    if (!hz) hz = strongest();
    go_live(hz ? hz : lo + (hi - lo) / 2);
}

/* ---------------------------------------------------------------- the pad --- */

enum { PAD_OFF, PAD_FREQ, PAD_FROM, PAD_TO };
static uint8_t s_pad;
static bool s_pad_bad;
static uint32_t s_from;
static char s_entry[16], s_pad_say[80];
static tui_rect s_pad_key[12], s_pad_act[3];

static void open_pad(int what)
{
    if (s_data >= 0) return;
    s_pad = (uint8_t)what;
    s_pad_bad = false;
    s_entry[0] = s_pad_say[0] = 0;
}

static int limits(ls_wf_src_t src, uint32_t (*r)[2], int max)
{
    const int n = ls_wf_source_limits(src, r, max);
    if (n || src != LS_WF_SRC_AUTO) return n;
    r[0][0] = 500000; r[0][1] = 1766000000;
    return 1;
}
static bool inside(uint32_t (*r)[2], int n, uint32_t hz)
{
    for (int i = 0; i < n; i++) if (hz >= r[i][0] && hz <= r[i][1]) return true;
    return false;
}

/* What the radio in use takes, and which fitted one could do it. */
static void say_limits(uint32_t hz)
{
    uint32_t r[4][2];
    const ls_wf_src_t src = ls_wf_source_get();
    int n = limits(src, r, 4), k = snprintf(s_pad_say, sizeof(s_pad_say), "%s takes ", radio_name());
    for (int i = 0; i < n; i++) {
        char t[24];
        ls_fr_text(r[i][0], r[i][1], t, sizeof(t));
        k += snprintf(s_pad_say + k, sizeof(s_pad_say) - (size_t)k, "%s%s", i ? ", " : "", t);
    }
    k += snprintf(s_pad_say + k, sizeof(s_pad_say) - (size_t)k, " MHz");
    const char *who = NULL;
    static const ls_rsel_radio_t SDR[2] = { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF };
    for (int i = 0; i < 2 && !who; i++)
        if (SDR[i] != in_use() && !ls_rsel_absent(SDR[i]) && hz >= 500000 && hz <= 1766000000) who = ls_rsel_name(SDR[i]);
    if (!who && in_use() != LS_RSEL_LORA && !ls_rsel_absent(LS_RSEL_LORA) && inside(r, ls_wf_source_limits(LS_WF_SRC_LORA, r, 4), hz))
        who = ls_rsel_name(LS_RSEL_LORA);
    if (!who && !c6() && ls_c6_source_fitted() && hz >= LS_C6_WF_MIN && hz <= LS_C6_WF_MAX) who = "C6";
    if (who) snprintf(s_pad_say + k, sizeof(s_pad_say) - (size_t)k, "; RADIO: %s can", who);
    s_pad_bad = true;
}

static void pad_done(void)
{
    uint32_t hz, r[4][2];
    s_pad_bad = false;
    if (atoi(s_entry) > 4294) { say_limits(UINT32_MAX); return; }     /* past 32 bits of hertz */
    if (!ls_fr_parse(s_entry, &hz)) { snprintf(s_pad_say, sizeof(s_pad_say), "MHz, like 446.1"); s_pad_bad = true; return; }
    if (!inside(r, limits(ls_wf_source_get(), r, 4), hz)) { say_limits(hz); return; }
    if (s_pad == PAD_FREQ) {
        if (go_live(hz)) s_pad = PAD_OFF;
        else { snprintf(s_pad_say, sizeof(s_pad_say), "%s", s_flash); s_pad_bad = true; }
        return;
    }
    if (s_pad == PAD_FROM) { s_from = hz; open_pad(PAD_TO); return; }
    uint32_t lo = s_from;
    const ls_wf_src_t src = source();
    const char *why = NULL;
    if (!ls_fr_order(&lo, &hz)) why = "FROM and TO are the same";
    else if (src != LS_WF_SRC_AUTO && ls_wf_source_set_view(src, LS_WF_VIEW_SWEEP, lo, hz, &why)) {
        id_close();
        unmark();
        s_pad = PAD_OFF;
        return;
    }
    snprintf(s_pad_say, sizeof(s_pad_say), "%s", why ? why : "This radio refused");
    s_pad_bad = true;
}

static void pad_char(char c)
{
    if (c == 't') { pad_done(); return; }
    if (c == 'x') { s_pad = PAD_OFF; return; }
    s_pad_bad = false;
    s_pad_say[0] = 0;
    if (c == 'c') s_entry[0] = 0;
    else if (c == 'd') ls_freq_entry_delete(s_entry);
    else ls_freq_entry_add(s_entry, sizeof(s_entry) - 1, c);
}

static bool pad_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_ESC) s_pad = PAD_OFF;
    else if (k == LS_TK_ENTER) pad_done();
    else if (k == LS_TK_BACKSPACE) pad_char('d');
    else if (k == LS_TK_CHAR && ((ch >= '0' && ch <= '9') || ch == '.')) pad_char(ch);
    return true;
}

/* The number pad every receiver has, over the lower part of the picture; the
   whole app on square glass. */
static void draw_pad(tui_surface *sf, tui_rect a)
{
    static uint32_t blink;
    const char *name = s_pad == PAD_FREQ ? NULL : s_pad == PAD_FROM ? "FROM" : "TO";
    char t[40], from[16];
    ls_fr_mhz(s_from, from, sizeof(from));
    blink++;
    if (ls_tui_is_square()) {
        uint32_t lo = 0, hi = 0;
        view_now(&lo, &hi);
        ls_sq_pad_draw(sf, a, lo + (hi - lo) / 2, s_entry, false, blink, s_pad_key, s_pad_act);
        const tui_rect top = tui_rect_make(a.x, a.y, a.w, 1);
        if (s_pad_bad || name) tui_hline(sf, top, a.x, a.y, a.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
        if (name) {
            if (s_pad == PAD_TO) snprintf(t, sizeof(t), " %s TO ", from);
            else snprintf(t, sizeof(t), " FROM ");
            tui_put_str(sf, top, a.x + 2, a.y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        }
        if (s_pad_bad) tui_put_str(sf, top, a.x + 1, a.y, s_pad_say, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        if (name) ls_sq_key(sf, s_pad_act[2], s_pad == PAD_FROM ? "NEXT" : "SWEEP", NULL, TUI_GREEN, true);
        return;
    }
    tui_fill(sf, a, ' ', TUI_DEFAULT_ATTR);
    if (s_pad_bad && !ls_tui_compact())
        tui_put_str(sf, a, a.x + 2, a.y, s_pad_say, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const tui_rect pad = ls_tui_compact() ? a : tui_rect_make(a.x, a.y + 1, a.w, a.h - 1);
    ls_freq_pad_draw(sf, pad, s_entry, false, blink, s_pad_key, s_pad_act);
    if (s_pad_bad && ls_tui_compact())
        tui_put_str(sf, a, a.x + 1, a.y + 1, s_pad_say, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    if (!name) return;
    if (s_pad == PAD_TO) snprintf(t, sizeof(t), "%s TO", from);
    else snprintf(t, sizeof(t), "FROM");
    if (!ls_tui_compact()) {
        tui_fill(sf, tui_rect_make(pad.x, pad.y, pad.w, 1), ' ', TUI_DEFAULT_ATTR);
        tui_put_str(sf, pad, pad.x + 2, pad.y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        ls_freq_key_draw(sf, s_pad_act[2], s_pad == PAD_FROM ? "NEXT" : "SWEEP", 0, TUI_GREEN, true);
    } else {
        strcat(t, "       ");
        tui_put_str(sf, pad, pad.x + 1, pad.y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
}

/* -------------------------------------------------------------- the range --- */

enum { ROW_CUSTOM = -1, ROW_KEEP = -2, ROW_DELETE = -3, ROW_C6 = -4, ROW_SPAN = 100, ROW_MINE = 200, ROW_BAND = 300 };
static int16_t s_row[LS_PICKER_MAX];
static int s_rows;

static void row_add(int what, const char *label, const char *detail)
{
    if (s_rows >= LS_PICKER_MAX) return;
    s_row[s_rows++] = (int16_t)what;
    ls_picker_add(label, detail);
}

/* What one row over that range costs, where it is over a second. The W16
   knows; the others go by the rows seen now, so it says about. */
/* Characters under the name on a key of the page and of the lists. */
#define KEY_ROOM (ls_tui_is_square() ? 10 : 11)
static void row_time(uint32_t lo, uint32_t hi, char *t, size_t n)
{
    uint32_t ms = 0, a = 0, b = 0;
    const char *about = "";
#if LS_HAS_SLIDES || LS_W16_HOST
    if (w16()) ms = w16_spec_pass_ms(hi - lo);
#endif
    if (!w16() && view_now(&a, &b) == LS_WF_VIEW_SWEEP && b > a) {
        ls_wf_stats_t st;
        ls_wf_stats(&st);
        if (st.pushes > 2) ms = (uint32_t)((uint64_t)st.row_ms * (hi - lo) / (b - a));
        about = "~";
    }
    if (ms < 1000) return;
    char s[16];
    snprintf(s, sizeof(s), "%s%lus", about, (unsigned long)(ms + 500) / 1000);
    if ((int)(strlen(t) + strlen(s)) < KEY_ROOM) { strcat(t, " "); strcat(t, s); }
    else snprintf(t, n, "row %s", s);
}

static void range_named(const char *name)
{
    uint32_t lo, hi;
    if (!name || view_now(&lo, &hi) != LS_WF_VIEW_SWEEP) return;
    if (!ls_fr_add(ls_fr_store(), lo, hi, name)) flash("16 ranges kept: delete one first");
    else flash(ls_fr_save() ? "Range kept" : "The range could not be written");
}

static void range_deleted(int i)
{
    if (ls_fr_delete(ls_fr_store(), i)) flash(ls_fr_save() ? "Range deleted" : "The change could not be written");
}

static void range_picked(int i)
{
    if (i < 0 || i >= s_rows) return;
    const int what = s_row[i];
    const ls_wf_src_t src = ls_wf_source_get();
    ls_fr_store_t *st = ls_fr_store();
    uint32_t lo, hi;
    if (what == ROW_CUSTOM) open_pad(PAD_FROM);
    else if (what == ROW_C6) { if (set_view(src, LS_WF_VIEW_SWEEP, LS_C6_WF_LO, LS_C6_WF_HI)) unmark(); }
    else if (what == ROW_KEEP) {
        char t[LS_FR_NAME];
        view_now(&lo, &hi);
        ls_fr_text(lo, hi, t, sizeof(t));
        ls_keyboard_open_lower("NAME THIS RANGE", t, LS_FR_NAME - 1, range_named);
    } else if (what == ROW_DELETE) {
        ls_picker_open("DELETE WHICH RANGE?", range_deleted);
        for (int k = 0; k < st->count; k++) {
            char t[24];
            ls_fr_text(st->range[k].lo, st->range[k].hi, t, sizeof(t));
            ls_picker_add(st->range[k].name, t);
        }
    } else if (what >= ROW_BAND) {
        if (!band_at(src, what - ROW_BAND, &lo, &hi)) {      /* one channel, or P25's control */
            if (ls_wf_preset_apply(src, what - ROW_BAND)) { id_close(); unmark(); }
        } else if (set_view(src, LS_WF_VIEW_SWEEP, lo, hi)) unmark();
    } else if (what >= ROW_MINE) {
        const ls_fr_range_t *r = &st->range[what - ROW_MINE];
        if (set_view(src, LS_WF_VIEW_SWEEP, r->lo, r->hi)) unmark();
    } else {
        uint32_t s[12];
        const int n = ls_wf_source_live_spans(src, s, 12);
        if (what - ROW_SPAN >= n) return;
        view_now(&lo, &hi);
        const uint32_t mid = lo + (hi - lo) / 2, half = s[what - ROW_SPAN] / 2;
        set_view(src, LS_WF_VIEW_LIVE, mid - half, mid + half);
    }
}

static void open_range(void)
{
    const ls_wf_src_t src = source();
    uint32_t lo = 0, hi = 0, a, b;
    char t[40];
    if (src == LS_WF_SRC_AUTO) return;
    const bool live = view_now(&lo, &hi) == LS_WF_VIEW_LIVE;
    const ls_fr_store_t *st = ls_fr_store();
    s_rows = 0;
    ls_picker_open(live ? "SPAN" : "RANGE", range_picked);
    if (live) {
        uint32_t s[12];
        const int n = ls_wf_source_live_spans(src, s, 12);
        for (int i = 0; i < n; i++) {
            ls_fr_span(s[i], t, sizeof(t));
            row_add(ROW_SPAN + i, t, s[i] == hi - lo ? "selected" : "");
        }
        for (int i = 0; src == LS_WF_SRC_P25 && i < ls_wf_preset_count(src); i++)
            row_add(ROW_BAND + i, ls_wf_preset_label(src, i), "control channel");
        return;
    }
    bool kept = false;
    row_add(ROW_CUSTOM, "CUSTOM RANGE", "FROM - TO");
    for (int i = 0; i < st->count; i++) {
        const bool on = st->range[i].lo == lo && st->range[i].hi == hi;
        kept |= on;
        ls_fr_short(st->range[i].lo, st->range[i].hi, KEY_ROOM, t, sizeof(t));
        if (!strcmp(t, st->range[i].name)) snprintf(t, sizeof(t), "yours");
        row_time(st->range[i].lo, st->range[i].hi, t, sizeof(t));
        row_add(ROW_MINE + i, st->range[i].name, on ? "selected" : t);
    }
    bool named = kept;
    const int n = src == LS_WF_SRC_C6 ? 0 : ls_wf_preset_count(src);
    for (int i = 0; i < n; i++) if (band_at(src, i, &a, &b) && a == lo && b == hi) named = true;
    if (src == LS_WF_SRC_C6 && lo == LS_C6_WF_LO && hi == LS_C6_WF_HI) named = true;
    if (!named) { ls_fr_short(lo, hi, KEY_ROOM, t, sizeof(t)); row_add(ROW_KEEP, "KEEP THIS RANGE", t); }
    if (src == LS_WF_SRC_C6) row_add(ROW_C6, "2.4 GHz", ls_tui_is_square() ? "2400-2484" : "2400-2483.5");
    for (int i = 0; i < n; i++) {
        snprintf(t, sizeof(t), "%s", ls_wf_preset_detail(src, i));
        const bool span = band_at(src, i, &a, &b);
        if (span) {
            ls_fr_short(a, b, KEY_ROOM, t, sizeof(t));
            row_time(a, b, t, sizeof(t));
        }
        /* The list colours a name by its words, and "band" is a search to it:
           these two stood out as if they were chosen. */
        const char *name = ls_wf_preset_label(src, i);
        if (!strcmp(name, "airband")) name = "aircraft";
        else if (!strcmp(name, "L band")) name = "1.1-1.5 G";
        row_add(ROW_BAND + i, name, span && a == lo && b == hi ? "selected" : t);
    }
    if (st->count) row_add(ROW_DELETE, "DELETE A RANGE", "one of yours");
}

/* ----------------------------------------------------------- the four keys --- */

static tui_rect s_plot;
static struct { uint32_t seen, lo, hi; bool on; } s_slide;

typedef struct { const char *label; char value[16]; char key; uint8_t hue; bool on; } page_key_t;
static int page_keys(page_key_t k[4])
{
    memset(k, 0, 4 * sizeof(k[0]));
    k[0] = (page_key_t){ .label = "RADIO", .key = 'r', .hue = TUI_CYAN };
    snprintf(k[0].value, sizeof(k[0].value), "%s", radio_name());
    if (s_data >= 0) {
        if (data_sources[s_data].field != LS_FIELD_NONE) return 1;
        k[1] = (page_key_t){ .label = "PREV", .key = 'k', .hue = TUI_CYAN, .value = "satellite" };
        k[2] = (page_key_t){ .label = "NEXT", .key = 'j', .hue = TUI_CYAN, .value = "satellite" };
        return 3;
    }
    uint32_t lo = 0, hi = 0;
    const bool none = ls_wf_source_get() == LS_WF_SRC_AUTO;
    const bool sweep = !none && view_now(&lo, &hi) == LS_WF_VIEW_SWEEP;
    if (s_slide.on) { lo = s_slide.lo; hi = s_slide.hi; }
    k[1] = (page_key_t){ .label = "FREQ", .key = 't', .hue = TUI_YELLOW };
    if (hi > lo) ls_fr_mhz(lo + (hi - lo) / 2, k[1].value, sizeof(k[1].value));
    else snprintf(k[1].value, sizeof(k[1].value), "MHz");
    k[2] = (page_key_t){ .label = "VIEW", .key = 'v', .hue = TUI_GREEN };
    snprintf(k[2].value, sizeof(k[2].value), "%s", none ? "--" : sweep ? "SWEEP" : "LIVE");
    k[3] = (page_key_t){ .label = "RANGE", .key = 'n', .hue = TUI_MAGENTA };
    if (hi <= lo) snprintf(k[3].value, sizeof(k[3].value), "--");
    else if (sweep) ls_fr_short(lo, hi, KEY_ROOM, k[3].value, sizeof(k[3].value));
    else ls_fr_span(hi - lo, k[3].value, sizeof(k[3].value));
    return 4;
}

static page_key_t s_key[4];
static bool s_whole;                     /* B: the picture alone, until a tap */
static tui_rect s_key_box[4];
static int s_keys;
static void draw_page_keys(tui_surface *sf, tui_rect r)
{
    s_keys = page_keys(s_key);
    for (int i = 0; i < s_keys; i++) {
        const tui_rect b = s_key_box[i] = ls_key_slot(r, s_keys, i);
        ls_key_paint(sf, b, ls_tr(s_key[i].label), s_key[i].value, s_key[i].hue | TUI_BRIGHT, false, "direct",
                     ls_key_split(r.w, s_keys, i));
    }
}

/* --------------------------------------------------------------- the tray --- */

static EXT_RAM_BSS_ATTR ls_rf_panel_t tray;
static uint8_t s_marks;                  /* ls_c6_mark_t */
static uint8_t s_step_at;
static const uint32_t STEPS[] = { 1250, 5000, 12500, 25000, 100000 };
static const uint32_t C6_STEPS[] = { 250000, 1000000, 5000000 };

static uint32_t step_hz(void)
{
    if (c6()) return C6_STEPS[s_step_at % 3];
    if (ls_wf_source_get() == LS_WF_SRC_P25) return 12500;
    if (ls_wf_source_get() == LS_WF_SRC_LORA) return STEPS[s_step_at % 5];
    if (FM.mode == FM_MODE_WFM) return fm_rx_step_at(FM_RX_WFM, FM.freq_hz);
    if (FM.mode == FM_MODE_AM) return fm_rx_step_at(fm_rx_of_demod(fm_hf_get()->demod), FM.freq_hz);
    if (FM.mode == FM_MODE_LISTEN) return fm_rx_step_at(FM_RX_NFM, FM.freq_hz);
    return settings_get_fm_step() ? settings_get_fm_step() : FM.mode == FM_MODE_ACARS ? 25000 : 12500;
}
static uint32_t dial_hz(void)
{
    if (ls_wf_source_get() == LS_WF_SRC_P25) return s_tune_freq_hz;
    uint32_t lo = 0, hi = 0;             /* a wide picture has no channel of its own */
    return ls_wf_source_get() == LS_WF_SRC_FM && view_now(&lo, &hi) == LS_WF_VIEW_LIVE && hi - lo <= 300000 ? FM.freq_hz : 0;
}

/* The frequency SAVE, TUNE and CAPTURE are about: the mark, or with none the
   channel LIVE is on. */
static uint32_t about_hz(void)
{
    uint32_t lo = 0, hi = 0;
    const uint32_t mark = ls_wf_pending();
    if (mark) return mark;
    if (view_now(&lo, &hi) == LS_WF_VIEW_SWEEP || hi <= lo) return 0;
    const uint32_t dial = dial_hz();
    return dial ? dial : lo + (hi - lo) / 2;
}
static void open_tune(uint32_t hz)
{
    if (!hz) hz = strongest();
    if (!hz) { flash("Tap a signal first"); return; }
    ls_tune_to_open(hz, in_use(), w16() ? "sweep here" : "FALLS LIVE", here, flash);
}

static const ls_opt_ctx_t *falls_options(void);
/* One look key, by the letter ls_wf_key takes. */
static void look(char id, const char *label, uint8_t hue)
{
    ls_btn_t b[LS_WF_BTNS];
    char v[LS_WF_BTNS][12];
    ls_rf_buttons(b, v);
    for (int i = 0; i < LS_WF_BTNS; i++)
        if (b[i].key == id) ls_rf_add(&tray, id, label, b[i].value, hue, b[i].on, false);
}

static void falls_tray(void)
{
    const ls_wf_src_t src = ls_wf_source_get();
    uint32_t lo = 0, hi = 0;
    const bool live = src != LS_WF_SRC_AUTO && view_now(&lo, &hi) == LS_WF_VIEW_LIVE;
    char t[16];
    static EXT_RAM_BSS_ATTR ls_rf_key_t fm[20];
    int nfm = 0;
    if (src == LS_WF_SRC_FM) {           /* the receiver's own keys, less what the page has */
        ls_rf_receiver(&tray, true);
        for (int i = tray.has_gain ? 2 : 0; i < tray.count && nfm < 20; i++)
            if (tray.keys[i].id != '\2' && !strchr("DNET", tray.keys[i].id)) fm[nfm++] = tray.keys[i];
        tray.count = tray.has_gain ? 2 : tray.count && tray.keys[0].id == '\2' ? 1 : 0;
    } else if (src == LS_WF_SRC_P25) ls_rf_gain(&tray, LS_RSEL_P25);
    else if (src == LS_WF_SRC_C6) ls_rf_gain(&tray, LS_GAIN_C6);
    else if (src == LS_WF_SRC_LORA && ls_wf_owns_iq()) ls_rf_gain(&tray, LS_RSEL_WATERFALL);

    if (tray.has_gain && tray.count > 1 && !strcmp(tray.keys[1].label, "AUTO")) {    /* says what is automatic */
        tray.keys[1].label = "AUTO GAIN";
        snprintf(tray.keys[1].value, sizeof(tray.keys[1].value), "%s", tray.gain.automatic ? "on" : "off");
        tray.keys[1].on = tray.gain.automatic;
    }
    if (live) { ls_fr_span(step_hz(), t, sizeof(t)); ls_rf_add(&tray, 'T', "STEP", t, TUI_BLUE, false, false); }
    const bool on = src != LS_WF_SRC_AUTO;      /* nothing to hold, save or tune with no radio in use */
    if (on) look('h', "HOLD", TUI_WHITE);
    if (on) look('z', "ZOOM", TUI_BLUE);
    look('p', "COLOURS", TUI_MAGENTA);
    look('c', "CONTRAST", TUI_MAGENTA);
    look('k', "PEAKS", TUI_MAGENTA);
    look('d', "SPEED", TUI_MAGENTA);
    look('f', "DETAIL", TUI_MAGENTA);
    look('s', "SPLIT", TUI_MAGENTA);
    if (src == LS_WF_SRC_C6) ls_rf_add(&tray, 'C', "CHANNELS", ls_c6_mark_name((ls_c6_mark_t)s_marks), TUI_CYAN, s_marks != 0, false);
    if (on) ls_rf_add(&tray, 'S', "SAVE FREQ", "", TUI_YELLOW, false, false);
    if (id_available()) ls_rf_add(&tray, 'I', "IDENTIFY", ls_wf_pending() ? "mark" : "strongest", TUI_GREEN, s_id == ID_RUN, false);
    /* With a mark set its TUNE key stands on the picture instead. */
    if (on && !ls_wf_pending()) ls_rf_add(&tray, 'Y', "TUNE", "", TUI_GREEN, false, false);
    if (src == LS_WF_SRC_FM || src == LS_WF_SRC_P25) ls_rf_add(&tray, 'E', "MODE", mode_face(), TUI_CYAN, false, false);
    look('i', "REF LEVEL", TUI_MAGENTA);
    look('g', "DYN RANGE", TUI_MAGENTA);
    look('a', "AVERAGE", TUI_MAGENTA);
    if (on) ls_rf_add(&tray, 'X', "CAPTURE", "", TUI_YELLOW, false, false);
    if (ls_opt_count(falls_options())) ls_rf_add(&tray, 'O', "FRONT END", "", TUI_WHITE, false, false);
    for (int i = 0; i < nfm; i++) ls_rf_add(&tray, fm[i].id, fm[i].label, fm[i].value, fm[i].hue, fm[i].on, fm[i].level);
    if (src == LS_WF_SRC_P25) {
        snprintf(t, sizeof(t), "%d%%", audio_volume_get());
        ls_rf_add(&tray, 'V', "VOLUME", t, TUI_GREEN, false, true);
    }
}

static void keep_marker(void)
{
    uint32_t hz = about_hz();
    if (!hz) hz = strongest();
    if (!hz) { flash("Tap a signal first"); return; }
    ls_freq_t e;
    memset(&e, 0, sizeof(e));
    e.hz = hz;
    const ls_wf_src_t src = ls_wf_source_get();
    const int m = ls_wf_source_wide_sdr() ? LS_FM_UNKNOWN :
        ls_freq_mode_parse(src == LS_WF_SRC_FM && FM.mode == FM_MODE_AM ?
                                    fm_hf_demod_label(fm_hf_get()->demod) : mode_face());
    e.mode = (uint8_t)(m >= 0 ? m : LS_FM_UNKNOWN);
    e.lat_e5 = e.lon_e5 = LS_FREQ_NOWHERE;
    ls_gps_get(&s_gps);
    if (s_gps.fix) {
        e.lat_e5 = (int32_t)lround(s_gps.lat_deg * 1e5);
        e.lon_e5 = (int32_t)lround(s_gps.lon_deg * 1e5);
        e.radius_km = 25;
    }
    char mhz[16], msg[96];
    ls_freq_mhz_text(hz, mhz, sizeof(mhz));
    snprintf(e.name, sizeof(e.name), "FALLS");
    snprintf(e.group, sizeof(e.group), "MINE");
    snprintf(e.tags, sizeof(e.tags), "falls");
    ls_freqs_keep(&e, msg, sizeof(msg));
    flash(msg);
}

/* ZOOM is the radio looking closer wherever it can: a crop only makes its
   points into blocks. The LR2021 and FM do that in the source; the C6 and the
   W16 are asked for the narrower range, inside the one ZOOM began at. */
static struct { ls_wf_src_t src; ls_wf_view_t view; uint32_t lo, hi; } s_before;
static bool zoom_in(ls_wf_owner_t owner, unsigned factor, uint32_t hz)
{
    const ls_wf_src_t src = ls_wf_source_get();
    if (src == LS_WF_SRC_LORA && !ls_wf_source_w16()) return ls_wf_source_zoom(owner, factor, hz);
    if (ls_wf_zoom() == 1) { s_before.src = src; s_before.view = view_now(&s_before.lo, &s_before.hi); }
    if (src != s_before.src || s_before.hi <= s_before.lo) return false;
    if (factor <= 1) return ls_wf_source_set_view(src, s_before.view, s_before.lo, s_before.hi, NULL);
    const uint32_t want = (s_before.hi - s_before.lo) / factor;
    const uint32_t mid = hz ? hz : s_before.lo + (s_before.hi - s_before.lo) / 2;
    if (s_before.view == LS_WF_VIEW_SWEEP) {
        uint32_t lo = mid > s_before.lo + want / 2 ? mid - want / 2 : s_before.lo;
        if (lo > s_before.hi - want) lo = s_before.hi - want;
        return ls_wf_source_set_view(src, LS_WF_VIEW_SWEEP, lo, lo + want, NULL);
    }
    uint32_t s[12];
    const int n = ls_wf_source_live_spans(src, s, 12);
    for (int i = 0; i < n; i++)
        if (s[i] <= want + want / 4 && s[i] >= want - want / 4)
            return ls_wf_source_set_view(src, LS_WF_VIEW_LIVE, mid - s[i] / 2, mid + s[i] / 2, NULL);
    return false;
}

/* The TUNE of the desk's own strip lands here as well. */
static bool tune_asked(ls_wf_owner_t owner, uint32_t hz)
{
    (void)owner;
    ls_wf_tune_reason(" ");
    open_tune(hz);
    return false;
}

static void o_capture(const ls_opt_t *o);
static void falls_adjust(char id, int dir)
{
    switch (id) {
    case 'E': open_mode_picker(); break;
    case 'S': keep_marker(); break;
    case 'I': identify(); break;
    case 'Y': open_tune(about_hz()); break;
    case 'C': s_marks = (uint8_t)((s_marks + 1) % LS_C6_MARK__COUNT); break;
    case 'O': ls_opt_open(falls_options()); break;
    case 'X': if (about_hz()) o_capture(NULL); else flash("Tap a signal first"); break;
    case 'T':
        if (ls_wf_source_get() == LS_WF_SRC_FM) ls_rf_adjust(id, dir);
        else if (ls_wf_source_get() != LS_WF_SRC_P25) s_step_at = (uint8_t)((s_step_at + 1) % (c6() ? 3 : 5));
        break;
    default: ls_rf_adjust(id, dir); break;
    }
}

/* -------------------------------------------------------------- OPTIONS ---- */

static void o_capture(const ls_opt_t *o)
{
    (void)o;
    if (!ls_action_capture_signal(about_hz())) flash("DISSECT is unavailable");
}
static const char *o_capture_why(const ls_opt_t *o) { (void)o; return about_hz() ? NULL : "tap a signal first"; }
static void o_capture_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const uint32_t hz = about_hz();
    if (hz) ls_fr_mhz(hz, out, n);
    else snprintf(out, n, "no mark");
}

/* The LR2021's front end in words that fit under a key's name; the table's own
   are whole lines, and a key drops those. */
static const char *lr_front_why(const ls_opt_t *o)
{
    const ls_opt_ctx_t *lr = &ls_rffe_ctx_lr;
    const ls_opt_t *full = lr && o->arg < lr->n ? &lr->opt[o->arg] : NULL;
    if (!full || !full->why_not || !full->why_not(full)) return NULL;
    return lr->opt[0].get(&lr->opt[0]) ? "chip is on" : "needs WIDE";
}
static const ls_opt_ctx_t *lr_front(void)
{
    static const char *const ON[2] = { "off", "on" }, *const WIDE[2] = { "125 kHz", "576 kHz" };
    static EXT_RAM_BSS_ATTR ls_opt_t opt[4];
    static ls_opt_ctx_t ctx;
    if (!&ls_rffe_ctx_lr || ls_rffe_ctx_lr.n > 4) return &ls_rffe_ctx_lr;
    if (!ctx.n) {
        ctx = ls_rffe_ctx_lr;
        for (int i = 0; i < ctx.n; i++) {
            opt[i] = ls_rffe_ctx_lr.opt[i];
            opt[i].arg = i;              /* the table's own rows leave it at 0 and never read it */
            opt[i].names = i ? WIDE : ON;
            if (opt[i].why_not) opt[i].why_not = lr_front_why;
        }
        ctx.opt = opt;
    }
    return &ctx;
}

/* The front end of the radio in use, straight from its own key: the rest is
   in the tray. The desk's window has no tray, so its list has that as well. */
static const ls_opt_ctx_t *falls_options(void)
{
    static const ls_opt_t MINE[] = {
        {.label = "CAPTURE", .kind = LS_OPT_ACTION, .act = o_capture, .show = o_capture_show,
         .why_not = o_capture_why, .leaves = true},
        LS_RFFE_MENUS,
    };
    static const char *const FROM[3] = { "REF", "RANGE", "AVG" }, *const NAME[3] = { "REF LEVEL", "DYN RANGE", "AVERAGE" };
    static EXT_RAM_BSS_ATTR ls_opt_t opt[3 + sizeof(MINE) / sizeof(MINE[0])];
    static ls_opt_ctx_t ctx;
    if (s_data >= 0) return NULL;
    if (!ls_tui_compact()) {
        const ls_rsel_radio_t r = in_use();
        return r == LS_RSEL_SDR_RTL ? &ls_rffe_ctx_rtl : r == LS_RSEL_SDR_HACKRF ? &ls_rffe_ctx_hackrf :
               r == LS_RSEL_LORA ? lr_front() : NULL;
    }
    if (!ctx.n) {
        const ls_opt_ctx_t *all = ls_wf_options();
        int n = 0;
        for (int k = 0; k < 3; k++)
            for (int i = 0; all && i < all->n; i++)
                if (!strcmp(all->opt[i].label, FROM[k])) { opt[n] = all->opt[i]; opt[n++].label = NAME[k]; }
        for (unsigned i = 0; i < sizeof(MINE) / sizeof(MINE[0]); i++) opt[n++] = MINE[i];
        ctx = (ls_opt_ctx_t){ .name = "FALLS", .job = -1, .opt = opt, .n = n };
    }
    ctx.radio = in_use();
    return &ctx;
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
/* A desk window: a menu bar and one toolbar with the page's four keys; the
   waterfall's own display controls stay its group box under the picture. */
static const char *const DESK_MENUS[] = { "Radio", "Signal" };
static void desk_fill(int which, ls_dui_menu_t *m)
{
    const bool data = s_data >= 0;
    const ls_wf_src_t src = ls_wf_source_get();
    if (which == 0) {
        ls_dui_menu_item(m, "Radio...", "R", 'r', 0);
        ls_dui_menu_item(m, "Frequency...", "T", 't', data ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Live or sweep", "V", 'v', data ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Range...", "N", 'n', data ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Mode...", "E", 'e', !data && (src == LS_WF_SRC_FM || src == LS_WF_SRC_P25) ? 0 : LS_DUI_OFF);
        if (data && data_sources[s_data].field == LS_FIELD_NONE) {
            ls_dui_menu_rule(m);
            ls_dui_menu_item(m, "Next satellite", "J", 'j', 0);
            ls_dui_menu_item(m, "Previous satellite", "K", 'k', 0);
        }
    } else {
        ls_dui_menu_item(m, "Open in...", "Y", 'y', data ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Save to FREQS", "X", 'x', data ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Identify", "Q", 'q', data || !id_available() ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Channel marks", "L", 'l', c6() ? 0 : LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Options...", "O", 'o', data ? LS_DUI_OFF : 0);
    }
}
static const ls_df_app_t DESK = { DESK_MENUS, 2, desk_fill, key, NULL, TUI_CYAN };
static void desk_tools(tui_surface *sf)
{
    s_keys = page_keys(s_key);
    for (int i = 0; i < s_keys; i++) {
        char t[40];
        snprintf(t, sizeof(t), "%s %s", s_key[i].label, s_key[i].value);
        ls_df_tool(sf, t, s_key[i].key, false, false, s_key[i].hue);
    }
    s_keys = 0;                          /* the toolbar takes the clicks */
    if (s_data >= 0) return;
    ls_df_gap();
    ls_df_tool(sf, "Options", 'o', false, false, TUI_CYAN);
}
#endif

/* ------------------------------------------------------------ the picture --- */

static tui_rect s_tune, s_frequency, s_retry;

static void draw_tune(tui_surface *sf, tui_rect area, int row)
{
    const uint32_t at = ls_wf_pending();
    if (!at) return;
    char text[16];
    snprintf(text, sizeof(text), "%u.%06u", (unsigned)(at / 1000000), (unsigned)(at % 1000000));
    s_tune = tui_rect_make(area.x + area.w - (ls_tui_is_square() ? 16 : 15), row, 15, 4);
    ls_sq_key(sf, s_tune, "TUNE", text, TUI_GREEN, false);
}

/* The channels of a service on a line of their own over the picture, each
   number over its middle. One that would touch its neighbour is left out. */
static void draw_marks(tui_surface *sf, tui_rect plot)
{
    uint32_t left, width;
    if (!ls_wf_window(&left, &width) || !width) return;
    const tui_rect r = tui_rect_make(plot.x, plot.y - 1, plot.w, 1);
    int end = r.x;
    for (int i = 0; i < ls_c6_mark_count((ls_c6_mark_t)s_marks); i++) {
        int ch;
        uint32_t hz, wide;
        char t[8];
        if (!ls_c6_mark_at((ls_c6_mark_t)s_marks, i, &ch, &hz, &wide) || hz < left || hz - left >= width) continue;
        const int n = snprintf(t, sizeof(t), "%d", ch);
        const int at = r.x + (int)((uint64_t)(hz - left) * r.w / width) - n / 2;
        if (at < end || at + n > r.x + r.w) continue;
        tui_put_str(sf, r, at, r.y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        end = at + n + 1;
    }
}

/* A sweep, and the C6 on one centre, have no dial that follows the finger:
   the drag moves the range, RANGE says where to, and it goes there when the
   finger lifts. */
static void follow_slide(int bottom)
{
    int x0, y0, x, y, cw, ch;
    const uint32_t seq = ls_tui_touch_drags(&x0, &y0, &x, &y);
    const bool lifted = seq != s_slide.seen;
    s_slide.seen = seq;
    const bool down = !lifted && ls_tui_touch_px(&x, &y, &x0, &y0, NULL);
    const bool was = s_slide.on;
    s_slide.on = false;
    uint32_t lo, hi, r[4][2];
    const ls_wf_src_t src = ls_wf_source_get();
    if ((!down && !lifted) || src == LS_WF_SRC_AUTO || ls_wf_zoom() != 1 || s_plot.h < 1 || ls_picker_active()) return;
    const ls_wf_view_t view = view_now(&lo, &hi);
    if (view != LS_WF_VIEW_SWEEP && src != LS_WF_SRC_C6 && !(src == LS_WF_SRC_FM && hi - lo > 300000)) return;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0 || y0 / ch >= bottom || !tui_rect_contains(s_plot, x0 / cw, y0 / ch)) return;
    if (!was && (abs(x - x0) < 10 || abs(x - x0) <= abs(y - y0))) return;
    if (down) ls_tui_touch_claim();
    const uint32_t span = hi - lo;
    int64_t by = -(int64_t)(x - x0) * span / (s_plot.w * cw), snap = 1000;
    while (snap * 100 < span) snap *= 10;
    by = by / snap * snap;
    /* Held inside the stretch the range is in. */
    const int n = ls_wf_source_limits(src, r, 4);
    const uint32_t mid = lo + span / 2;
    for (int i = 0; i < n; i++) {
        if (mid < r[i][0] || mid > r[i][1]) continue;
        const uint32_t edge = view == LS_WF_VIEW_LIVE ? span / 2 : 0;
        if ((int64_t)lo + by < (int64_t)r[i][0] - edge) by = (int64_t)r[i][0] - edge - lo;
        if ((int64_t)hi + by > (int64_t)r[i][1] + edge) by = (int64_t)r[i][1] + edge - hi;
    }
    s_slide.lo = (uint32_t)(lo + by);
    s_slide.hi = (uint32_t)(hi + by);
    s_slide.on = down;
    if (lifted && by) { if (set_view(src, view, s_slide.lo, s_slide.hi)) unmark(); }
}

/* Nothing runs yet. The RADIO key names the receiver chosen last, so this
   says what that one is doing and does not claim that none was chosen. */
static void draw_notice(tui_surface *sf, tui_rect body, const char *why)
{
    const ls_wf_idle_t idle = ls_wf_source_idle();
    const char *progress = ls_wf_source_progress(), *status = ls_wf_source_idle_reason();
    char t[40];
    bool missing = false;
    if (idle == LS_WF_IDLE_NONE) {
        ls_rsel_hw_t hw;
        ls_rsel_hw(&hw);
        missing = !hw.present[LS_RSEL_SDR_RTL] && !hw.present[LS_RSEL_SDR_HACKRF] &&
                  !hw.present[LS_RSEL_LORA] && !ls_wf_source_w16();
        snprintf(t, sizeof(t), "%s is not started", radio_name());
        status = missing ? "No receiver detected" : t;
    }
    ls_panel_notice(sf, body, "WATERFALL", progress ? progress : status ? status : why,
                    missing ? "Plug in an SDR or tap RADIO" :
                    idle == LS_WF_IDLE_NONE ? "Tap RADIO to start it or another" :
                    idle == LS_WF_IDLE_BUSY ? "Stop owner or change RADIO" :
                    idle == LS_WF_IDLE_FAILED ? "Choose another RADIO or retry" : NULL);
}

static void draw_body(tui_surface *sf, tui_rect body)
{
    if (s_data >= 0) { draw_data(sf, body); return; }
    const char *why = ls_wf_idle_reason();
    const ls_wf_idle_t idle = ls_wf_source_idle();
    if (ls_wf_source_get() == LS_WF_SRC_P25 && in_use() == LS_RSEL_LORA && !P25.lr_iq_active) {
        char title[24];
        snprintf(title, sizeof(title), "P25 / %s", ls_rsel_name(LS_RSEL_LORA));
        ls_panel_notice(sf, body, title, "I/Q acquiring", LS_TEXT(t_scr_falls_waiting_for_the_iq, "waiting for the IQ stream"));
        return;
    }
    if (idle == LS_WF_IDLE_CHIP_FAILED || (idle == LS_WF_IDLE_FAILED && ls_wf_source_get() == LS_WF_SRC_LORA)) {
        const int w = body.w < 36 ? body.w : 36, h = body.h < 10 ? body.h : 10;
        tui_rect panel = tui_rect_make(body.x + (body.w - w) / 2, body.y + (body.h - h) / 2, w, h - 4);
        ls_panel_notice(sf, panel, radio_name(), ls_wf_source_idle_reason(), NULL);
        s_retry = tui_rect_make(panel.x, panel.y + panel.h, w, 4);
        ls_key_paint(sf, s_retry, "RETRY", NULL, TUI_GREEN | TUI_BRIGHT, false, "direct", 0);
        return;
    }
    /* HOLD keeps the picture even when its source has gone quiet. With no
       radio in use what is left of an older visit is nobody's picture. */
    if ((why || (idle == LS_WF_IDLE_NONE && ls_wf_source_get() == LS_WF_SRC_AUTO) || idle == LS_WF_IDLE_BUSY || idle == LS_WF_IDLE_FAILED || idle == LS_WF_IDLE_STARTING) && !ls_wf_cfg()->paused) {
        draw_notice(sf, body, why);
        return;
    }
    const uint32_t dial = dial_hz();
    const ls_wf_src_t src = ls_wf_source_get();
    const ls_wf_header_t header = {
        .dial_hz = dial, .mode = c6() ? "WI-FI PAUSED" : radio_name(),
        .level_pct = -1, .dial_hit = &s_frequency,
    };
    if (ls_tui_compact()) ls_wf_draw_header(sf, body, &header);
    else {
        uint32_t lo, hi;
        const bool sweep = view_now(&lo, &hi) == LS_WF_VIEW_SWEEP;
        ls_wf_scope(dial, sweep && src != LS_WF_SRC_C6 ? 1250 : step_hz(), body.y + body.h - 1);
        const bool marks = c6() && s_marks && body.h > 12;
        s_plot = ls_wf_draw_live(sf, marks ? tui_rect_make(body.x, body.y + 1, body.w, body.h - 1) : body, &header, true);
        if (marks) {                     /* the header moves up a line, the channels stand under it */
            tui_cell *at = &sf->back[body.y * sf->w];
            memcpy(at, at + sf->w, sizeof(*at) * (size_t)sf->w);
            tui_fill(sf, tui_rect_make(body.x, body.y + 1, body.w, 1), ' ', TUI_DEFAULT_ATTR);
            draw_marks(sf, s_plot);
            s_frequency.y--;
        }
        if (s_plot.h >= 4) draw_tune(sf, body, s_plot.y);
    }
    s_wf_on = true;
}

static void draw(tui_surface *sf, tui_rect area)
{
    const bool square = ls_tui_is_square();
#if LS_TUI_HAS_COMPACT
    const bool desk = ls_dui_desk() && area.w >= 50 && area.h >= 16;
#else
    const bool desk = false;
#endif
    s_wf_on = false;
    s_retry.h = s_tune.h = s_frequency.h = 0;
    s_keys = 0;
    id_task();
    if ((s_id == ID_DONE || s_id == ID_FAIL) && esp_timer_get_time() - s_id_at > 20000000) s_id = ID_IDLE;
    if (s_data < 0 && !(s_id == ID_RUN && s_id_direct)) {
        ls_wf_source_pump();
        ls_wf_set_tuner(tune_asked);
        if (ls_wf_source_get() == LS_WF_SRC_C6 || ls_wf_source_get() == LS_WF_SRC_LORA) ls_wf_set_zoomer(zoom_in);
    }

    /* Rows for the four levels of the tray; less when the spectrum is tall. */
    const int split = ls_wf_cfg()->split_pct;
    const int limit = square ? (split > 25 ? 4 : 8) : ls_tui_is_wide() ? (split > 50 ? 4 : 8) : split <= 50 ? 20 : 12;
    ls_rf_begin(&tray, area, s_data < 0 && !s_pad, limit);
    tui_rect face = area;
    if (tray.enabled) face.h--;

    if (s_pad && square) { draw_pad(sf, face); return; }
    tui_rect body = face;
#if LS_TUI_HAS_COMPACT
    if (desk) {
        body = ls_df_begin(sf, area, &DESK, true);
        desk_tools(sf);
        body = tui_rect_make(body.x + 1, body.y, body.w - 2, body.h);
        if (s_pad) { draw_pad(sf, tui_rect_make(body.x, body.y, body.w, 2)); body.y += 2; body.h -= 2; }
    } else
#endif
    if (s_pad) {
        const int h = ls_tui_is_wide() ? (face.h * 6 + 5) / 10 : 32;
        body.h -= h;
        draw_pad(sf, tui_rect_make(face.x, face.y + body.h, face.w, h));
    } else if (!s_whole && face.h > 5 && face.w >= 24) {
        body.h -= 4;
        draw_page_keys(sf, tui_rect_make(face.x, face.y + body.h, face.w, 4));
    }
    follow_slide(tray.enabled ? tray.top : area.y + area.h);
    /* The picture goes on under an open tray: turning the tray's page must not tune it. */
    if (tray.enabled && tray.depth) ls_tui_touch_limit(tray.top);
    draw_body(sf, body);
    ls_tui_touch_limit(0);
    if (!s_wf_on) s_plot.h = 0;
    id_draw(sf, body);
    if (s_flash[0] && s_flash_ttl > 0) {
        s_flash_ttl--;
        const tui_rect line = tui_rect_make(body.x + 1, body.y + body.h - 1, body.w - 2, 1);
        tui_fill(sf, line, ' ', TUI_DEFAULT_ATTR);
        tui_put_str(sf, line, line.x, line.y, s_flash, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
    if (tray.enabled) {
        if (tray.depth) falls_tray();
        ls_rf_draw(&tray, sf, area, falls_adjust);
    }
#if LS_TUI_HAS_COMPACT
    if (desk) ls_df_end(sf);
#endif
}

/* ------------------------------------------------------------ in and out --- */

static void enter(void)
{
    const bool back = ls_tui_screen_came_back() && (s_left.src != LS_WF_SRC_AUTO || s_left.data >= 0);
    s_data = -1;
    s_pad = PAD_OFF;
    s_flash_ttl = 0;
    s_slide.on = s_whole = false;
    ls_c6_source_register(true);
    ls_rtl_source_register(true);
    ls_rsel_track(LS_RSEL_WATERFALL, rsel_in_use);
    const ls_rsel_radio_t saved = ls_rsel_saved(LS_RSEL_WATERFALL);
    if (saved == LS_RSEL_SDR_RTL || saved == LS_RSEL_SDR_HACKRF) s_sdr = saved;
    if (back) {                          /* as it was before the mark was opened elsewhere */
        if (s_left.data >= 0) { ls_wf_source_select(LS_WF_SRC_AUTO); show_data(s_left.data); return; }
        if (s_left.src == LS_WF_SRC_FM || s_left.src == LS_WF_SRC_P25) ls_wf_source_sdr(s_sdr);
        if (ls_wf_source_start(s_left.src) && s_left.hi > s_left.lo)
            ls_wf_source_set_view(s_left.src, s_left.view, s_left.lo, s_left.hi, NULL);
        return;
    }
    s_c6_agreed = false;
    const int data = data_of(saved);
    /* A W16 on the bus answers for the LoRa choice where no chip is fitted. */
    const ls_rsel_radio_t radio = saved == LS_RSEL_LORA && ls_wf_source_w16() ? saved : ls_rsel_resolved(LS_RSEL_WATERFALL);
    ls_wf_source_select(LS_WF_SRC_AUTO);
    if (data >= 0) show_data(data);
    else if (saved == LS_RSEL_NONE && ls_wf_source_get() != LS_WF_SRC_AUTO) { }   /* never chosen here: what runs is what shows */
    else if ((radio == LS_RSEL_SDR_RTL || radio == LS_RSEL_SDR_HACKRF) && !ls_rsel_absent(radio)) pick_sdr(radio);
    else if (radio == LS_RSEL_LORA && !ls_wf_source_blocked(LS_WF_SRC_LORA)) ls_wf_source_select(LS_WF_SRC_LORA);
#ifdef LSSIM_AIR
    if (getenv("LSSIM_C6_WIDE") && !strcmp(getenv("LSSIM_C6_WIDE"), "1")) c6_answer(0);
#endif
}

static void leave(void)
{
    /* The range that comes back is the one chosen, not the part ZOOM showed. */
    if (s_data < 0 && ls_wf_zoom() > 1 && ls_wf_source_get() == s_before.src && s_before.hi &&
        zoom_in(LS_WF_OWNER_NONE, 1, 0)) ls_wf_zoom_drop();
    s_before.hi = 0;
    s_left.data = s_data;
    s_left.src = s_data < 0 ? ls_wf_source_get() : LS_WF_SRC_AUTO;
    s_left.lo = s_left.hi = 0;
    if (s_left.src != LS_WF_SRC_AUTO) s_left.view = view_now(&s_left.lo, &s_left.hi);
    id_close();
    if (s_data >= 0) ls_field_watch(false);
    s_data = -1;
    if (s_left.src == LS_WF_SRC_C6) ls_wf_source_select(LS_WF_SRC_AUTO);
    ls_c6_source_register(false);
    ls_rtl_source_register(false);
    ls_wf_set_tuner(NULL);
    ls_wf_set_zoomer(NULL);
    ls_wf_source_release();
}

/* ----------------------------------------------------------------- input --- */

/* The picture is dragged, not swiped away; a data view goes to the next
   satellite. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy;
    if (!ls_tui_is_square() || !dx) return false;
    if (s_data >= 0) return key(LS_TK_CHAR, dx < 0 ? 'j' : 'k');
    return tui_rect_contains(s_plot, col, row);
}

static bool key(ls_tk_t k, char ch)
{
    if (s_pad) return pad_key(k, ch);
    if (ls_rf_key(&tray, k, ch, falls_adjust)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, ch)) return true;
#endif
    if (s_retry.h > 0 && k == LS_TK_ENTER) {
        if (!ls_wf_source_start(LS_WF_SRC_LORA)) open_radio_picker();
        return true;
    }
    if (k != LS_TK_CHAR) return s_data < 0 && ls_wf_key(k, ch);
    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    if (s_data >= 0) {
        if (ch == 'r') { open_radio_picker(); return true; }
        if (data_sources[s_data].field != LS_FIELD_NONE || (ch != 'j' && ch != 'k')) return false;
        const int n = s_gps.sat_count > LS_GPS_MAX_SATS ? LS_GPS_MAX_SATS : s_gps.sat_count;
        if (n) s_satellite = (s_satellite + (ch == 'j' ? 1 : n - 1)) % n;
        return true;
    }
    switch (ch) {
    case 'r': open_radio_picker(); return true;
    case 't': open_pad(PAD_FREQ); return true;
    case 'v': case 'w': toggle_view(); return true;
    case 'n': open_range(); return true;
    case 'e': open_mode_picker(); return true;
    case 'x': keep_marker(); return true;
    case 'i': case 'q': identify(); return true;
    case 'l': if (c6()) falls_adjust('C', 1); return true;
    case 'y': case ' ': open_tune(about_hz()); return true;
    case 'u': return ls_wf_key(k, 'i');
    case 'b': s_whole = !s_whole; return true;
    default: break;
    }
    if (ls_opt_key(falls_options(), ch)) return true;
    return ls_wf_key(k, ch);
}

static bool touch(int col, int row)
{
    if (s_pad) {
        const char c = ls_freq_pad_hit(s_pad_key, s_pad_act, col, row);
        if (c) pad_char(c);
        return true;
    }
    if (s_whole) { s_whole = false; return true; }
    if (tui_rect_contains(s_tune, col, row) && (!tray.enabled || row < tray.top)) { open_tune(ls_wf_pending()); return true; }
    if (ls_rf_touch(&tray, col, row, falls_adjust)) return true;
    if ((s_id == ID_DONE || s_id == ID_FAIL) && s_id_card.h > 0 && tui_rect_contains(s_id_card, col, row)) { s_id = ID_IDLE; return true; }
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_touch(col, row)) return true;
#endif
    if (tui_rect_contains(s_retry, col, row)) return key(LS_TK_ENTER, 0);
    for (int i = 0; i < s_keys; i++)
        if (tui_rect_contains(s_key_box[i], col, row)) return key(LS_TK_CHAR, s_key[i].key);
    if (tui_rect_contains(s_frequency, col, row)) { open_pad(PAD_FREQ); return true; }
    return s_wf_on && ls_wf_touch(col, row);
}

#ifndef ESP_PLATFORM
/* Everything that can be pressed now, for the test that looks for one
   function in two places: 0 page, 1 tray, 2 OPTIONS. */
int ls_falls_controls(ls_falls_control_t *out, int max)
{
    int n = 0;
    page_key_t k[4];
    const int page = page_keys(k);
    for (int i = 0; i < page && n < max; i++) { out[n] = (ls_falls_control_t){ .where = 0, .id = k[i].key, .label = k[i].label }; n++; }
    if (s_data >= 0) return n;
    tray.count = 0;
    tray.has_gain = false;
    falls_tray();
    for (int i = 0; i < tray.count && n < max; i++) { out[n] = (ls_falls_control_t){ .where = 1, .id = tray.keys[i].id, .label = tray.keys[i].label }; n++; }
    const ls_opt_ctx_t *o = falls_options();
    for (int i = 0; o && i < o->n && n < max; i++)
        if (ls_opt_applies(o, i)) { out[n] = (ls_falls_control_t){ .where = 2, .id = 0, .label = o->opt[i].label }; n++; }
    return n;
}
#endif

const ls_tui_screen_t ls_scr_falls = {
    /* No `radio`: opening the waterfall must not start and un-mute a receiver
       nobody asked for. It says so instead, and RADIO, FREQ, VIEW or RANGE
       starts one. */
    .name = "FALLS",
    .hint = "R radio  T freq  V view  N range  ; more",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
};

/* Before the module leaves memory (ls_mod.c). */
bool ls_falls_release(void);
bool ls_falls_release(void)
{
    ls_c6_source_register(false);
    ls_rtl_source_register(false);
    ls_rtl_run_end();
    ls_rsel_track(LS_RSEL_WATERFALL, NULL);
    return true;
}
