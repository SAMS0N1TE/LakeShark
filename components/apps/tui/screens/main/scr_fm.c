#include "fm_lr_dsp.h"
#include "ls_lora.h"
#include "../../ls_calls.h"
#include "ls_textpack.h"
/* FM screen: VFO on one page, decoded pages on another.

   `FM` is a plain global like `P25`, and `FM.scan_db[256]` is a bare
   float array the sweep writes into - so the spectrum needs no widget, no
   canvas and no allocation, only a loop that maps bins to columns. */
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_i18n.h"
#include "../../ls_radio_panel.h"
#include "../../ls_deskui.h"
#include "../../ls_tui_touch.h"
#include "../../ls_input_ev.h"
#include "../../ls_slider_drag.h"
#include "../../ls_level.h"
#include "../../ls_numpad.h"
#include "../../ls_box.h"
#include "../../ls_options.h"
#include "../../ls_rffe_ui.h"
#include "scan_engine.h"
#include "settings.h"
#include "scan_channels.h"
#include "../../ls_motion.h"
#include "../../ls_text.h"
#include "fm_same_view.h"
#include "fm_aprs_view.h"
#include "fm_ais_view.h"
#include "fm_rds_view.h"
#include "fm_stations.h"
#include "fm_air_view.h"
#include "fm_sstv_view.h"
#include "fm_band.h"
#include "../../ls_app.h"
#include "apps/fm/fm_memory.h"
#include "apps/fm/fm_bcast.h"
#include "apps/fm/fm_wx.h"

#include <stdio.h>
#include <string.h>

#include "apps/fm/fm_state.h"
#include "apps/fm/fm_dsp.h"
#include "apps/acars/acars_app.h"
#include "apps/fm/aprs_store.h"
#include "apps/fm/fm_mode_label.h"
#include "apps/fm/fm_hf.h"
#include "apps/fm/fm_spectrum.h"
#include "radio/ls_radio_hf.h"
#include "../../ls_fieldkit.h"
#include "rtlsdr_dev.h"
#include "hf_demod.h"
#include "../../ls_braille.h"
#include "audio/audio_out.h"
#include "lakeshark_backend.h"

#include "../../ls_quick.h"
#include "../../ls_freqs.h"
#include "../../ls_here.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_field.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "../../ls_tui_ui.h"
#include "../../ls_waterfall.h"
#include "../../ls_scope.h"
#include "../../ls_key_face.h"
#include "apps/fm/fm_pan.h"
#include "../../ls_rf_panel.h"
#include "../../ls_square_tune.h"
#include "../../ls_glyph.h"
#include "../../ls_wf_source.h"
#include "../../rx_panels/rx_pages.h"
#include "../../ls_pager_log.h"
#include "../../ls_pager_view.h"
#include "../../ls_vdl2_view.h"
#include "../../rx_panels/rx_tape.h"

static bool s_details;
static char s_hint[96] = "LEFT/RIGHT tune  UP/DOWN controls  M details";
static ls_radio_panel_t s_radio = { .focus = -1 };
static ls_radio_view_t s_view;
static uint32_t s_standby = 152600000;
static int s_page;          /* 0 vfo, 1 pages, 2 sweep */

/* The same free-running blink MESH and REC already use (scr_mesh.c
   s_blink, scr_rec.c s_blink): incremented once a draw, read back as
   `(s_blink / 12) & 1`. CARRIER read "OPEN" in plain green the instant
   squelch broke and sat there in exactly the same green for as long as it
   stayed open - a burst and a held carrier looked identical at a glance,
   which is the one distinction a squelch light exists to make. */
static uint32_t s_blink;
static ls_sq_falls_t s_falls;

/* What a thumb can reach without leaving the screen. */

static const fm_mode_t FM_MODES[] = {
    FM_MODE_LISTEN, FM_MODE_WFM, FM_MODE_AM, FM_MODE_POCSAG,
    FM_MODE_FLEX, FM_MODE_ACARS, FM_MODE_SAME, FM_MODE_APRS, FM_MODE_AIS,
};
#define N_MODES ((int)(sizeof(FM_MODES) / sizeof(FM_MODES[0])))
static int s_last_mode = -1;
/* Set when show_page asked the receiver to change mode. Those requests are
   asynchronous - ls_wf_fm_sweep and choose_mode only queue a handoff - so
   FM.mode still holds the old value when show_page returns, and the change
   lands a frame or two later. Without this the draw below read that late
   change as "the mode moved on its own" and re-derived the page from it:
   leaving SPECTRUM for VFO restored POCSAG, which maps to the PAGER page, so
   the tap appeared to select the wrong button. Only a change nobody asked
   for should move the page. */
static bool s_mode_requested;

/* POCSAG ON THE LORA CHIP.

   When RADIO puts the pager on the LoRa socket's chip, POCSAG runs there:
   the LoRa Labs paging engine (ls_field, LS_LAB_POCSAG) at this receiver's
   frequency and baud, the SDR handed back, and the PAGER tab listing what
   the chip decodes. FLEX and the other modes stay on the SDR. */
static bool s_lora_pager;       /* POCSAG is running on the LoRa chip     */
static bool s_pager_leaving;    /* a mode away from POCSAG was asked for */
static uint32_t s_lora_hz;
static int s_lora_baud;
static ls_lab_mode_t s_lora_was;
/* The chip matches one sync word, so it hears one polarity at a time where
   the SDR's decoder takes both. Until frames arrive it changes polarity
   every LORA_FLIP_US, and holds the one that syncs. */
#define LORA_FLIP_US  5000000
#define LORA_HOLD_US 30000000
static bool s_lora_inv;
static int s_lora_search_baud = 1200;
/* What OPTIONS asked for: 0 both in turn, 1 normal, 2 inverted. */
static int s_lora_pol;
static int64_t s_lora_flip_at;
static uint32_t s_lora_rx;
EXT_RAM_BSS_ATTR static ls_field_state_t s_field;

static ls_rsel_job_t fm_job(void)
{
    if (FM.mode == FM_MODE_POCSAG || FM.mode == FM_MODE_FLEX) return LS_RSEL_PAGER;
    if (FM.mode == FM_MODE_ACARS) return LS_RSEL_ACARS;
    return LS_RSEL_FM;
}

/* The radio really in use: the chip while it pages, otherwise the dongle
   the receiver holds. */
static ls_rsel_radio_t fm_in_use(void)
{
    return (s_lora_pager || FM.lr_iq_active) ? LS_RSEL_LORA : ls_rsel_sdr_held_by("fm");
}

/* What the LoRa chip's I/Q can do for the mode on the dial. */
static bool lora_carries(void)
{
    return (ls_rsel_sx_iq() ? fm_sx_supported : fm_lr_supported)(FM.freq_hz, FM.mode);
}
/* It pages through that I/Q (app_fm.c). The FSK route here is for an SX1262
   without it. */
static bool lora_iq(void) { return ls_lora_chip() == LS_LORA_CHIP_LR20XX || ls_rsel_sx_iq(); }

static void lora_pager_stop(bool give_back)
{
    if (!s_lora_pager) return;
    s_lora_pager = false;
    ls_field_direct(false);
    ls_field_mode(s_lora_was);
    if (give_back) ls_tui_radio_want("FM");
}

static void lora_pager_sync(void)
{
    if (s_pager_leaving && FM.mode != FM_MODE_POCSAG) s_pager_leaving = false;
    const bool want = FM.mode == FM_MODE_POCSAG && !s_pager_leaving &&
                      !lora_iq() &&
                      ls_rsel_resolved(LS_RSEL_PAGER) == LS_RSEL_LORA &&
                      ls_lora_rx_range_ok(ls_lora_caps(), FM.freq_hz, FM.freq_hz);
    if (want && !s_lora_pager) {
        if (!ls_field_start()) return;
        ls_field_snapshot(&s_field);
        s_lora_was = s_field.mode;
        s_lora_pager = true;
        s_lora_hz = 0;
        s_lora_baud = 0;
        s_lora_inv = false;
        s_lora_search_baud = 1200;
        s_lora_rx = s_field.pages;
        s_lora_flip_at = esp_timer_get_time() + LORA_FLIP_US;
        ls_field_mode(LS_LAB_POCSAG);
        ls_field_direct(true);
        ls_tui_radio_want(NULL);            /* the SDR goes back */
    } else if (!want && s_lora_pager) {
        lora_pager_stop(true);
    }
    if (!s_lora_pager) return;
    ls_field_snapshot(&s_field);
    /* AUTO visits both rates in each allowed polarity. */
    const int64_t now = esp_timer_get_time();
    if (s_field.pages > s_lora_rx) {
        s_lora_rx = s_field.pages;
        s_lora_flip_at = now + LORA_HOLD_US;
    } else if ((!s_lora_pol || FM.pocsag_auto) && now >= s_lora_flip_at) {
        if (FM.pocsag_auto) {
            s_lora_search_baud = s_lora_search_baud == 1200 ? 2400 : 1200;
            if (!s_lora_pol && s_lora_search_baud == 1200) s_lora_inv = !s_lora_inv;
        } else s_lora_inv = !s_lora_inv;
        s_lora_flip_at = now + LORA_FLIP_US;
        s_lora_hz = 0;
    }
    s_lora_rx = s_field.pages;
    /* A polarity chosen in OPTIONS is held, and taking it is a retune. */
    if (s_lora_pol && s_lora_inv != (s_lora_pol == 2)) {
        s_lora_inv = s_lora_pol == 2;
        s_lora_hz = 0;
    }
    const int asked = FM.pocsag_auto ? s_lora_search_baud : FM.pocsag_baud;
    const int baud = asked == 2400 ? 2400 : 1200;
    if (FM.freq_hz == s_lora_hz && baud == s_lora_baud) return;
    ls_lora_cfg_t cfg = s_field.config;
    cfg.freq_hz = FM.freq_hz;
    cfg.invert_iq = s_lora_inv;
    cfg.cal_min_mhz = (uint16_t)(FM.freq_hz / 4000000u * 4u);
    cfg.cal_max_mhz = cfg.cal_min_mhz + 4;
    ls_fsk_cfg_t fsk = s_field.fsk;
    fsk.bitrate = (uint32_t)baud;
    if (ls_field_configure(&cfg) && ls_field_configure_fsk(&fsk)) {
        s_lora_hz = FM.freq_hz;
        s_lora_baud = baud;
    }
}

/* A different dongle than the one held: the receiver starts again on it.
   The chip needs nothing here; the next frame's sync moves the pager. */
static void radio_chosen(ls_rsel_radio_t radio)
{
    fm_wfm_prefer_lr(false);
    const ls_rsel_radio_t held = ls_rsel_sdr_held_by("fm");
    if ((radio == LS_RSEL_SDR_RTL || radio == LS_RSEL_SDR_HACKRF) &&
        held != LS_RSEL_NONE && held != radio) ls_rsel_restart_sdr();
}

/* Outside the broadcast band, keep the offer to use narrow FM. */
static bool hf_on(void);
static bool choose_mode(fm_mode_t mode);
static const char *lr_offer(void)
{
    if (FM.mode != FM_MODE_WFM || hf_on() || lora_carries()) return NULL;
    /* Asked as the RADIO list would be, for NFM here. */
    ls_rsel_fm_context(FM.freq_hz, true);
    const bool can = !ls_rsel_cant(LS_RSEL_FM, LS_RSEL_LORA) && !ls_rsel_absent(LS_RSEL_LORA);
    ls_rsel_fm_context(FM.freq_hz, lora_carries());
    static char text[48];
    snprintf(text, sizeof(text), "or tap here for NFM on the %s", ls_rsel_name(LS_RSEL_LORA));
    return can ? text : NULL;
}
static void lr_offer_take(void) { if (lr_offer()) choose_mode(FM_MODE_LISTEN); }

/* The square glass without its receiver: why, else NULL. */
static const char *square_gone(void)
{
    if (ls_tui_is_square() && s_lora_pager && ls_rsel_absent(LS_RSEL_LORA)) return "NO RADIO";
    const ls_rsel_sdr_state_t s = ls_tui_is_square() && !s_lora_pager ? ls_rsel_sdr_missing(fm_job()) : LS_RSEL_SDR_HERE;
    return s == LS_RSEL_SDR_GONE ? "RTL-SDR DROPPED OFF" : s == LS_RSEL_SDR_NONE ? "NO RTL-SDR" : NULL;
}
static const char *square_need(void)
{
    const char *need = ls_rsel_sdr_need(true);
    if (FM.freq_hz < FM_LR_MIN_HZ && ls_lora_chip() == LS_LORA_CHIP_LR20XX) return need;
    return strstr(need, "W16") ? need : "RTL-SDR, HackRF or a LoRa radio";
}
static void open_radio(void) { ls_rsel_fm_context(FM.freq_hz, lora_carries()); ls_rsel_open_capture(fm_job(), radio_chosen, FM.freq_hz); }


/* SHORTWAVE. HF is AM mode handing its audio to the HF demodulators
   (fm_hf.h): below 30 MHz, or any SSB/CW/SAM. The screen keeps every shared
   control and changes what the glass says: the sideband on the rail, the
   demod line, and a passband scope where the activity trace sits. */
static bool hf_on(void)
{
    return !(FM.lr_iq_active && fm_hf_get()->demod == FM_HF_AM) &&
           FM.freq_hz >= LS_HF_MIN_HZ &&
           fm_hf_chain(FM.mode == FM_MODE_AM, FM.freq_hz, fm_hf_get()->demod);
}

/* The one place that says what shortwave is on the radio in use. A common
   RTL-SDR below 24 MHz is on direct sampling, and measured on the bench
   (2026-12-23) it hears nothing there: so the page says so and shows no
   band, rather than the converter's own noise as if it were one. When a
   driver path is shown to hear, this is what changes. */
static bool no_shortwave(void)
{
    return ls_rsel_effective(fm_job()) == LS_RSEL_SDR_RTL &&
           ls_rtl_path_for(LS_HF_MIN_HZ, rtl_adapter_blog_v4()) == LS_RTL_PATH_DIRECT_Q;
}
static bool shortwave_deaf(void) { return FM.freq_hz < LS_RTL_TUNER_MIN_HZ && no_shortwave(); }
#define SHORTWAVE_DEAF "THIS DONGLE CANNOT DO SHORTWAVE"

/* The receiver's mode (fm_hf.h's one list: NFM WFM AM SAM USB LSB CW DSB),
   or -1 in a decoder mode or a sweep. */
static int rx_now(void)
{
    switch (FM.mode) {
    case FM_MODE_LISTEN: return FM_RX_NFM;
    case FM_MODE_WFM:    return FM_RX_WFM;
    case FM_MODE_AM:     return fm_rx_of_demod(fm_hf_get()->demod);
    default:             return -1;
    }
}

/* Each mode's colour, on the strip, the rail and the filter keys: FM green,
   AM and SAM yellow, the sidebands magenta, CW cyan, DSB blue. */
static const uint8_t RX_HUE[FM_RX_COUNT] = {
    TUI_GREEN, TUI_GREEN, TUI_YELLOW, TUI_YELLOW, TUI_MAGENTA, TUI_MAGENTA, TUI_CYAN, TUI_BLUE,
};

/* What the MODE key and the rail call the receiver now. */
static const char *mode_word(void)
{
    if (scan_engine_seek_direction() < 0) return "SEEK <";
    if (scan_engine_seek_direction() > 0) return "SEEK >";
    if (FM.mode == FM_MODE_SCAN) return "SWEEP";
    const int rx = rx_now();
    return rx >= 0 ? fm_rx_label_now(rx) : fm_mode_label(FM.mode);
}

/* The band the dial is in, for the BAND key; between bands, the part of the
   spectrum it is. */
static const char *hf_band_word(void)
{
    const int b = fm_hf_band_find(FM.freq_hz);
    if (b >= 0) return fm_hf_band(b)->name;
    const uint32_t mhz = FM.freq_hz / 1000000u;
    return mhz < 30 ? "HF" : mhz >= 118 && mhz < 137 ? "AIR" : mhz < 300 ? "VHF" : "UHF";
}

static void hf_band_picked(int index)
{
    if (s_lora_pager) { s_pager_leaving = true; lora_pager_stop(true); }
    lakeshark_fm_frequency_lock(false);
    if (!fm_hf_band_apply(index)) return;
    s_page = 0;
    ls_wf_source_release();
}

/* Every band, named with the demod and dial it lands on: one tap to a
   station from anywhere in FM. */
static void open_hf_band_picker(void)
{
    ls_picker_open("SHORTWAVE BAND", hf_band_picked);
    const int cur = hf_on() ? fm_hf_band_find(FM.freq_hz) : -1;
    for (int i = 0; i < fm_hf_band_count(); ++i) {
        const fm_hf_band_t *b = fm_hf_band(i);
        char detail[24];
        snprintf(detail, sizeof(detail), "%s %.3f", fm_hf_demod_label(b->demod), b->dial_hz / 1e6);
        ls_picker_add(b->name, detail);
        if (i == cur) ls_picker_kind(i, LS_PICK_SET, true);
    }
}

static int mode_page(fm_mode_t mode)
{
    if (mode == FM_MODE_SCAN) return 2;
    if (mode == FM_MODE_POCSAG || mode == FM_MODE_FLEX ||
        mode == FM_MODE_SAME || mode == FM_MODE_APRS || mode == FM_MODE_AIS || mode == FM_MODE_ACARS) return 1;
    return 0;
}

static bool choose_mode(fm_mode_t mode)
{
    /* NFM is an FM demodulator.  A previously enabled mixed channel scan
       must not silently pull P25 into this screen. */
    if (mode == FM_MODE_LISTEN) scan_engine_set_mixed(false);
    /* Off the chip first, so the receiver is running to take the mode. */
    if (mode != FM_MODE_POCSAG && s_lora_pager) {
        s_pager_leaving = true;
        lora_pager_stop(true);
    }
    ls_args_t args = {0};
    args.n = 1;
    args.v[0].kind = LS_VAL_TEXT;
    args.v[0].s = fm_mode_command_name(mode);
    ls_val_t result;
    if (ls_action_call("fm.submode", &args, &result,
                       ls_quick_grant_builtin()) != LS_ACT_OK) return false;
    s_last_mode = (int)FM.mode;
    s_page = mode_page(mode);
    if (mode != FM_MODE_SCAN) ls_wf_source_release();
    return true;
}

/* A demodulator on the frequency the dial is on, the way a receiver's mode
   switch works: NFM to USB stays where it is. (choose_mode is a mode with a
   place of its own - WFM goes back to the last broadcast station.) CW again
   changes its side. */
static bool choose_rx(int rx)
{
    if (rx < 0 || rx >= FM_RX_COUNT) return false;
    if (rx == FM_RX_CW && rx_now() == FM_RX_CW) {
        fm_hf_set_cw_lower(!fm_hf_get()->cw_lower);
        return true;
    }
    if (rx == FM_RX_NFM) scan_engine_set_mixed(false);
    if (s_lora_pager) { s_pager_leaving = true; lora_pager_stop(true); }
    ls_args_t args = {0};
    args.n = 1;
    args.v[0].kind = LS_VAL_TEXT;
    args.v[0].s = fm_rx_label(rx);
    ls_val_t result;
    if (ls_action_call("fm.rx", &args, &result, ls_quick_grant_builtin()) != LS_ACT_OK)
        return false;
    s_page = 0;
    ls_wf_source_release();
    return true;
}

/* The D key: the next mode along the strip, round to the first. */
static void rx_cycle(int direction)
{
    const int rx = rx_now();
    choose_rx(rx < 0 ? FM_RX_NFM : (rx + direction + FM_RX_COUNT) % FM_RX_COUNT);
}

/* The picker: the modes with a place of their own first, in the order they
   always had, then the demodulators that stay on this frequency, then the
   shortwave bands. */
#define N_RX_ROWS (FM_RX_COUNT - FM_RX_SAM)
static void mode_picked(int index)
{
    if (index >= 0 && index < N_MODES) {
        /* AM is plain AM: not whichever of the family was last on. */
        if (FM_MODES[index] == FM_MODE_AM) fm_hf_set_demod(FM_HF_AM);
        choose_mode(FM_MODES[index]);
    } else if (index >= N_MODES && index < N_MODES + N_RX_ROWS) {
        choose_rx(FM_RX_SAM + index - N_MODES);
    } else if (index == N_MODES + N_RX_ROWS) open_hf_band_picker();
}

static void open_mode_picker(void)
{
    const int rx = rx_now();
    ls_picker_open(FM.mode==FM_MODE_SCAN ? "STOP SWEEP / MODE" : "RECEIVER MODE", mode_picked);
    for (int i = 0; i < N_MODES; ++i) {
        const bool on = FM_MODES[i] == FM_MODE_LISTEN ? rx == FM_RX_NFM
                      : FM_MODES[i] == FM_MODE_WFM ? rx == FM_RX_WFM
                      : FM_MODES[i] == FM_MODE_AM ? rx == FM_RX_AM
                      : FM.mode == FM_MODES[i];
        ls_picker_add(fm_mode_label(FM_MODES[i]),
                      on ? "selected" : FM.mode==FM_MODE_SCAN ? "stops sweep" : "select mode");
    }
    for (int i = FM_RX_SAM; i < FM_RX_COUNT; ++i)
        ls_picker_add(i == FM_RX_CW && rx == FM_RX_CW ? fm_rx_label_now(i) : fm_rx_label(i),
                      i == rx ? (i == FM_RX_CW ? "selected - again for the other side" : "selected")
                              : "on this frequency");
    /* Last, so every mode keeps its row: HF opens straight onto the bands. */
    const bool deaf = no_shortwave();
    ls_picker_add("SHORTWAVE", deaf ? "this dongle cannot" : "HF bands: AM SSB CW");
}

static const ls_quick_t QUICK[] = {
    /* See scr_p25.c: typing a frequency is the common case. */
    { .label = "TUNE", .kind = LS_QUICK_ACTION, .action = "fm.tune",
      .key = 't' },
    { .label = "VOLUME", .kind = LS_QUICK_STEP, .action = "audio.volume",
      .value = "sys.volume", .delta = 5, .lo = 0, .hi = 100,
      .key = '+', .key_down = '-' },
    { .label = "GAIN", .kind = LS_QUICK_STEP, .action = "fm.gain",
      .value = "fm.gain", .delta = 2.0f, .lo = 0, .hi = 50,
      .key = 'u', .key_down = 'j' },
    /* Not 'w': RUN SWEEP claims it in key() and returns before the quick bar
       is consulted, so squelch down never ran and the sweep toggled instead. */
    /* A letter opens exact entry, a pair nudges. 'q' is the SQUELCH button
       on the control row, so the nudge pair is 's' and 'a'. Not 'w': RUN
       SWEEP had it and key() returns before the quick bar is consulted. */
    { .label = "SQUELCH", .kind = LS_QUICK_STEP, .action = "fm.sql",
      .value = "fm.sql", .delta = 1.0f, .lo = 0, .hi = 100,
      .key = 's', .key_down = 'a' },
};
#define N_QUICK ((int)(sizeof(QUICK) / sizeof(QUICK[0])))

/* Where the panel was drawn, so the hit test asks the same geometry. */

static uint32_t tune_step_hz(void)
{
    /* The receiver's modes each keep a step of their own (fm_rx_step_at);
       the decoders keep the one shared step they always had. */
    const int rx = rx_now();
    if (rx >= 0) return fm_rx_step_at(rx, FM.freq_hz);
    uint32_t chosen = settings_get_fm_step();
    if (chosen) return chosen;
    if (FM.mode == FM_MODE_WFM) return 100000;
    if (FM.mode == FM_MODE_AM) {
        if (FM.freq_hz >= 26965000 && FM.freq_hz <= 27405000) return 10000;
        if (FM.freq_hz >= 29000000 && FM.freq_hz <= 29200000) return 5000;
        return 25000;
    }
    if (FM.mode == FM_MODE_ACARS) return 25000;
    return 12500;
}

static void tune_step_label(char *out, size_t n)
{
    ls_radio_tune_step_label(tune_step_hz(), out, n);
}

static bool tune_to(int64_t hz)
{
    scan_engine_stop();
    /* Every receiver mode tunes down into HF (direct sampling, or the
       HackRF); the decoders keep the tuner's floor. */
    const int64_t floor_hz = rx_now() >= 0 ? LS_HF_MIN_HZ : LS_RTL_TUNER_MIN_HZ;
    if (hz < floor_hz) hz = floor_hz;
    if (hz > 1766000000) hz = 1766000000;
    ls_args_t args = {0};
    args.n = 1;
    args.v[0].kind = LS_VAL_INT;
    args.v[0].i = (int32_t)hz;
    ls_val_t result;
    /* Release, tune, then hold the new carrier. See tuned_fm in
       ls_action_builtin.c: locking first captured the frequency being left,
       which every other path then refused to move away from. */
    const bool locked = lakeshark_fm_frequency_locked();
    lakeshark_fm_frequency_lock(false);
    const bool ok = ls_action_call("fm.freq_hz", &args, &result,
                                   ls_quick_grant_builtin()) == LS_ACT_OK;
    lakeshark_fm_frequency_lock(ok || locked);
    return ok;
}

static bool tune_step(int direction)
{
    return tune_to((int64_t)FM.freq_hz + direction * (int64_t)tune_step_hz());
}

static void cycle_tune_step(void)
{
    /* Each mode cycles its own short list: 10 Hz up for SSB and CW, 1 kHz
       up for AM, 5 kHz up for NFM. */
    const int rx = rx_now();
    if (rx >= 0) fm_rx_step_cycle(rx, FM.freq_hz);
    else settings_set_fm_step(ls_radio_tune_step_next(tune_step_hz()));
}

static void seek_tune(int direction)
{
    if (scan_engine_seek_direction()) { scan_engine_stop(); return; }
    /* Seek uses normal LISTEN and its qualified squelch, as the scanner does. */
    uint32_t lo = FM.lr_iq_active ? 104000000u
                : rx_now() >= 0 ? LS_HF_MIN_HZ : LS_RTL_TUNER_MIN_HZ;
    uint32_t hi = 1766000000u;
    if (FM.scan_stop_hz > FM.scan_start_hz && FM.freq_hz >= FM.scan_start_hz &&
        FM.freq_hz <= FM.scan_stop_hz) {
        if (FM.scan_start_hz > lo) lo = FM.scan_start_hz;
        if (FM.scan_stop_hz < hi) hi = FM.scan_stop_hz;
    }
    (void)scan_engine_seek(FM.freq_hz, tune_step_hz(), direction, lo, hi);
}

/* RECEIVER and SIGNAL used to be two boxes, eighteen rows in portrait, and
   carried squelch, volume and gain a second time on top of the buttons that
   set them. They are one panel now, the way P25's DECODE / SIGNAL is: the
   readouts a thumb watches, in label/value pairs, with the level bar inline.
   What is set somewhere shows its value where it is set and nowhere else. */
#define STATUS_ROWS      8      /* portrait: frequency, readouts, bar, gate */
/* The VFO page measures its own glass; see lcd_split below. */
#define STATUS_ROWS_WIDE 5      /* landscape: one line, the bar, the gate   */

static int kv(tui_surface *sf, tui_rect box, int x, int y, const char *k,
              const char *v, uint8_t vattr)
{
    k = ls_tr(k);
    v = ls_tr(v);
    tui_put_str(sf, box, x, y, k, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    x += (int)strlen(k) + 1;
    tui_put_str(sf, box, x, y, v, vattr);
    return x + (int)strlen(v) + 3;
}

/* WHAT EACH MODE CAN SAY ABOUT THE SIGNAL AND THE SQUELCH.

   Every FM mode measures quieting: NFM and the pager, APRS and SAME decoders
   from the narrowband discriminator's noise, WFM from how far its envelope is
   from constant (fm_dsp.c). AM, and ACARS on its AM channel, measure carrier
   level. AIS reads raw I/Q with no channel demodulator here, so its meter is
   the I/Q level; a sweep's is the strongest signal the sweep has found.

   NFM and WFM gate on their respective noise readings. AM and HF gate on
   level. Pager voice and the continuous weather speaker use NFM. */
typedef enum { SIG_NONE, SIG_QUIETING, SIG_CARRIER, SIG_LEVEL } sig_kind_t;

static const char *receiver_text(void)
{
    ls_iq_control_status_t status;
    fm_get_receiver_status(&status);
    if (status.tune_state == LS_IQ_RESULT_FAILED) return "TUNE FAILED";
    if (status.tune_state == LS_IQ_RESULT_PENDING) return "WAITING";
    if (status.receiver_streaming) return NULL;
    if (status.receiver_error == LS_RADIO_ERR_TIMEOUT) return "STALLED";
    if (status.receiver_error == LS_RADIO_OK || status.receiver_error == LS_RADIO_ERR_BUSY)
        return "WAITING";
    if (status.receiver_error == LS_RADIO_ERR_DISCONNECTED ||
        status.receiver_error == LS_RADIO_ERR_UNAVAILABLE) return "OFFLINE";
    return "FAILED";
}

static sig_kind_t sig_kind(void)
{
    /* POCSAG on the LoRa chip has handed the SDR back: nothing here is
       measuring, so there is nothing to read. */
    if (s_lora_pager || receiver_text() || square_gone() || shortwave_deaf()) return SIG_NONE;
    switch (FM.mode) {
    case FM_MODE_LISTEN: case FM_MODE_WFM:  case FM_MODE_POCSAG:
    case FM_MODE_FLEX:   case FM_MODE_APRS: case FM_MODE_SAME:
        return SIG_QUIETING;
    case FM_MODE_AM: case FM_MODE_ACARS: return SIG_CARRIER;
    case FM_MODE_AIS: case FM_MODE_SCAN: return SIG_LEVEL;
    default: return SIG_NONE;
    }
}

/* How far along the meter the signal is, 0 to 1. AM's meter spans the same
   0 to 10.0% the squelch is set on, so the gate lands where it was set. AIS's
   I/Q level is an RMS, which a full-scale carrier puts at 0.71, so it reads
   doubled, as RX HEAD's meter reads it. */
static float sig_level(sig_kind_t kind)
{
    float s = kind == SIG_CARRIER ? FM.iq_level * 10.0f
            : kind == SIG_QUIETING ? 1.0f - FM.noise
            : FM.mode == FM_MODE_SCAN ? FM.scan_peak_db
                                      : FM.iq_level * 2.0f;
    if (!(s >= 0.0f)) s = 0.0f;
    if (s > 1.0f) s = 1.0f;
    return s;
}

/* Whether this mode's audio waits on the SQUELCH setting. FM and AM gate
   their speaker on it; POCSAG does when the channel is heard beside the
   decoder (rx_voice), and SAME when the weather speaker is always on
   (fm_wx.c). Everything else gates nothing. Unlike the panel's readings this
   does not wait on the receiver: it is a setting, and a setting is true
   whether or not the dongle is streaming. */
static bool mode_has_squelch(void)
{
    switch (FM.mode) {
    case FM_MODE_LISTEN: case FM_MODE_WFM: case FM_MODE_AM: return true;
    case FM_MODE_POCSAG: return FM.pager_voice && !s_lora_pager;
    case FM_MODE_SAME:   return fm_bcast_wx_audio() == FM_WX_AUDIO_ON;
    default:             return false;
    }
}

/* Data-only modes still show a carrier on the narrowband meter. */
static float carrier_gate(sig_kind_t kind)
{
    return kind == SIG_QUIETING && !mode_has_squelch() ? 1.0f - FM_NFM_CARRIER_NOISE : 0.0f;
}

/* The CARRIER readout: the squelch, OPEN or closed, where there is one; where
   there is none, whether quieting says a carrier is there; and where a level
   cannot say, that nothing is gated. `lit` is the open squelch, which blinks,
   or a carrier found. */
typedef struct { const char *key, *word; bool lit, open; } carrier_t;

static carrier_t carrier_state(sig_kind_t kind)
{
    carrier_t c = { "CARRIER", "--", false, false };
    if (kind == SIG_NONE) return c;
    if (mode_has_squelch()) {
        c.lit = c.open = FM.squelch_open;
        c.word = c.open ? "OPEN" : "SHUT";
    } else if (carrier_gate(kind) > 0.0f) {
        c.lit = sig_level(kind) > carrier_gate(kind);
        c.word = c.lit ? "PRESENT" : "none";
    } else {
        c.key = "SQUELCH";
        c.word = "NONE";
    }
    return c;
}

/* The meter's gate mark and the trace's colour break: the squelch where
   there is one, the carrier test where there is only that. */
static float sig_gate(sig_kind_t kind)
{
    if (!mode_has_squelch()) return carrier_gate(kind);
    const int sql = lakeshark_fm_squelch_get();
    if (kind != SIG_QUIETING || sql <= 0) return sql * 0.01f;
    return 1.0f - (FM.mode == FM_MODE_WFM ? fm_wfm_squelch_gate(sql) : fm_nfm_squelch_gate(sql));
}

/* HF's squelch opens at a level on the dB meter: say the level. */
static bool hf_squelch_text(char *out, size_t n)
{
    if (!hf_on()) return false;
    if (lakeshark_fm_squelch_get() <= 0) snprintf(out, n, "OPEN");
    else snprintf(out, n, "%.0fdB", (double)fm_hf_squelch_dbfs(lakeshark_fm_squelch_get()));
    return true;
}

/* The setting, in the units the mode's squelch reads it in; "NONE" where the
   mode has no squelch, which "--" only looked like a fault for. */
static void squelch_text(char *out, size_t n)
{
    if (hf_squelch_text(out, n)) return;
    if (!mode_has_squelch()) snprintf(out, n, "NONE");
    else if (FM.mode == FM_MODE_AM) snprintf(out, n, "%d.%d%%", lakeshark_fm_squelch_get() / 10,
                                             lakeshark_fm_squelch_get() % 10);
    else snprintf(out, n, "%d%%", lakeshark_fm_squelch_get());
}

static const char *squelch_hint(void)
{
    if (hf_on()) return "0 open; 1-100 is -110 to -20 dBFS";
    return FM.mode == FM_MODE_AM ? "carrier level, tenths of a percent"
                                 : "0 opens on anything, 100 on nothing";
}

/* WHAT THE PAGER DECODER THAT IS RUNNING HAS COUNTED.

   POCSAG on an SDR fills FM.pocsag_*, FLEX fills FM.flex_*, and POCSAG on the
   chip is counted in the ls_field snapshot, which has packets heard and pages
   but no lock and no codeword errors. Every other mode runs no pager decoder,
   and then there is nothing to show. */
typedef rx_pager_counts_t pager_counts_t;

static pager_counts_t pager_counts(void)
{
    pager_counts_t c = {0};
    if (FM.mode == FM_MODE_POCSAG && s_lora_pager) {
        c.on = c.chip = true;
        c.baud = s_lora_baud;
        c.pages = s_field.pages;
        c.heard = s_field.rx;
    } else if (FM.mode == FM_MODE_POCSAG) {
        c.on = c.tape = true;
        c.sync = FM.pocsag_sync;
        c.baud = FM.pocsag_lock_baud ? FM.pocsag_lock_baud : FM.pocsag_baud;
        c.pages = FM.pocsag_pages;
        c.errs = FM.pocsag_cw_errs;
        c.frames = FM.pocsag_frames;
        c.addr = FM.pocsag_addr;
        c.msg = FM.pocsag_msg;
    } else if (FM.mode == FM_MODE_FLEX) {
        c.on = true;
        c.sync = FM.flex_sync;
        c.pages = FM.flex_pages;
        c.errs = FM.flex_cw_errs;
    }
    return c;
}

EXT_RAM_BSS_ATTR static ls_radio_glass_t s_glass;
static sig_kind_t s_sig_kind;    /* what that peak was measured on    */
/* The dial spins and the mode wipes. Both are frame-counted off s_blink, and
   both are covering something the radio is really doing: a retune has a
   settle time before the squelch is allowed to open, and a mode change tears
   the receiver down and builds it again. The motion is the length of the
   wait, so it reads as the radio working rather than as decoration. */
/* The level meter and the squelch gate under it, one row each.

   QUIETING, NOT LEVEL. This bar used to read FM.iq_level, the carrier level
   across the whole IQ block, and it barely moved: measured on hardware, dead
   air 3% and the strongest local broadcast 5%. An FM receiver measures signal
   by how much a carrier quietens the discriminator, so the bar reads the
   inverse of the noise the squelch is already measuring. Same bench:
   broadcast 0.46 of full hiss, dead air 0.81 to 0.97, which is most of the
   bar's travel. That also puts the squelch on this scale, so the gate is a
   mark under the bar and can be set by eye. */
static void draw_level(tui_surface *sf, tui_rect box, int x0, int y, int w,
                       sig_kind_t kind, bool open, bool gate_row)
{
    const uint8_t lab = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    tui_put_str(sf, box, x0, y, ls_tr("SIG"), lab);
    const int bx = x0 + 4;
    const int bw = w - 9;
    if (bw < 4) return;
    if (kind == SIG_NONE) {
        /* No reading in this mode, so no bar and no gate to mark on it. */
        tui_put_str(sf, box, bx, y, ls_tr("--"), LS_ATTR_DIM);
        return;
    }
    const float sig = sig_level(kind);
    /* Peak hold, decaying, so a burst between two looks still registers. */
    if (sig >= s_glass.hold) s_glass.hold = sig;
    else                   s_glass.hold -= (s_glass.hold - sig) * 0.06f;

    const int lit  = (int)(sig * (float)bw);
    const int hold = (int)(s_glass.hold * (float)bw);
    for (int i = 0; i < bw; i++) {
        const bool on = i < lit;
        uint8_t c = on ? (i > bw * 3 / 4 ? TUI_RED | TUI_BRIGHT
                        : i > bw / 2     ? TUI_YELLOW | TUI_BRIGHT
                                         : TUI_GREEN | TUI_BRIGHT)
                       : (TUI_BLACK | TUI_BRIGHT);
        char g = on ? '|' : '.';
        if (!on && i == hold && hold > lit) {
            g = '^';
            c = TUI_WHITE | TUI_BRIGHT;
        }
        tui_put_char(sf, box, bx + i, y, g, TUI_ATTR(c, TUI_BLACK));
    }
    char pct[6];
    snprintf(pct, sizeof(pct), "%3d%%", (int)(sig * 100.0f + 0.5f));
    tui_put_str(sf, box, bx + bw + 1, y, pct,
                TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (!gate_row) return;

    int gate = (int)(sig_gate(kind) * (float)bw);
    if (gate < 0) gate = 0;
    if (gate >= bw) gate = bw - 1;
    tui_put_char(sf, box, bx + gate, y + 1, '^',
                 TUI_ATTR(open ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN | TUI_BRIGHT,
                          TUI_BLACK));
    tui_put_str(sf, box, x0, y + 1, ls_tr("SQL"),
                TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
}

/* The frequency, spinning over a retune. A retune is not instant, so neither
   is the readout: the dial runs from where it was to where it is going over
   the settle, and the digits still moving are the ones drawn bright. */
static int draw_dial(tui_surface *sf, tui_rect box, int x, int y, bool centre)
{
    const uint32_t hz = FM.freq_hz;
    const uint8_t val = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t moving = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    char buf[24], settled[24];
    const uint32_t shown = s_page == 2 ? hz : ls_radio_glass_tick(&s_glass, hz);
    snprintf(buf, sizeof(buf), "%u.%04u MHz", (unsigned)(shown / 1000000u),
             (unsigned)((shown % 1000000u) / 100u));
    snprintf(settled, sizeof(settled), "%u.%04u MHz",
             (unsigned)(hz / 1000000u), (unsigned)((hz % 1000000u) / 100u));
    const int n = (int)strlen(buf);
    if (centre) x = box.x + (box.w - n) / 2;
    for (int i = 0; buf[i]; i++) {
        const bool differs = settled[i] && buf[i] != settled[i];
        tui_put_char(sf, box, x + i, y, buf[i], differs ? moving : val);
    }
    return x + n + 3;
}

/* What the decoder or the tone gate adds, after the carrier. */
static int draw_extra(tui_surface *sf, tui_rect box, int x, int y, bool step_too)
{
    const uint8_t good = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim  = LS_ATTR_DIM;
    char buf[24];
    const pager_counts_t pc = pager_counts();
    if (pc.on) {
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)pc.pages);
        x = kv(sf, box, x, y, "PAGES", buf, pc.pages ? good : dim);
        if (pc.chip) {
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)pc.heard);
            x = kv(sf, box, x, y, "HEARD", buf, pc.heard ? good : dim);
        } else {
            x = kv(sf, box, x, y, "SYNC", pc.sync ? "LOCKED" : "hunting",
                   pc.sync ? good : dim);
        }
    } else if (FM.mode == FM_MODE_WFM) {
        /* The station's name and type, as RDS gives them. */
        char station[40];
        fm_rds_glass_line(station, sizeof(station));
        if (station[0]) x = kv(sf, box, x, y, "RDS", station, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    } else if (FM.mode == FM_MODE_LISTEN && FM.tone_show) {
        const bool lock = FM.tone_detected.selection != 0;
        fm_tone_label(FM.tone_detected.selection, buf, sizeof(buf));
        tui_put_char(sf, box, x, y, ls_motion_pip(lock), good);
        x = kv(sf, box, x + 2, y, lock ? "TONE LOCK" : "TONE", lock ? buf : "--",
               lock ? good : dim);
    }
    /* The step [ and ] move by: nowhere else says it. */
    if (step_too && FM.mode != FM_MODE_SCAN && x + 12 <= box.x + box.w - 2) {
        const uint32_t step = tune_step_hz();
        if (step < 1000u) snprintf(buf, sizeof(buf), "%uHz", (unsigned)step);
        else if (step % 1000u) snprintf(buf, sizeof(buf), "%u.%uk", (unsigned)(step / 1000u),
                                   (unsigned)(step % 1000u / 100u));
        else snprintf(buf, sizeof(buf), "%uk", (unsigned)(step / 1000u));
        x = kv(sf, box, x, y, "STEP", buf, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
    return x;
}

static void draw_vfo(tui_surface *sf, tui_rect r)
{
    const char *receiver = s_lora_pager ? NULL : receiver_text();
    if (!receiver) receiver = square_gone();
    const sig_kind_t kind = sig_kind();
    const carrier_t car  = carrier_state(kind);
    const bool     open  = car.open;
    const bool     wide  = ls_tui_is_wide();
    const uint8_t good  = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t val   = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim   = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t warn  = TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK);
    char buf[24];

    if (ls_dui_desk()) ls_radio_bezel(sf, r, "RECEIVER / SIGNAL");   /* black glass, sunk */
    else tui_box(sf, r, ls_tr("RECEIVER / SIGNAL"), TUI_ATTR(TUI_CYAN, TUI_BLACK));
    const int inner = r.h - 2;
    const int iw = r.w - 4;
    if (inner < 1 || iw < 16) return;
    const int x0 = r.x + 2;
    const int last = r.y + r.h - 2;
    int y = r.y + 1;

    if (receiver) s_glass.hold = 0.0f;
    if (kind != s_sig_kind) { s_glass.hold = 0.0f; s_sig_kind = kind; }

    /* Landscape puts the frequency and the readouts on one line; portrait
       gives the frequency its own, centred, with air under it when there is
       room. */
    int x = draw_dial(sf, r, x0, y, !wide);

    /* A mode change tears the receiver down and brings it back. The wipe is
       that gap, made visible, across the frequency line. */
    ls_radio_glass_wipe(&s_glass, sf, r, y, y + 1, (int)FM.mode);
    if (!wide) {
        x = x0;
        y += inner >= 6 ? 2 : 1;
    }
    if (y > last) return;

    /* CARRIER blinks while open, so a burst and a held carrier differ. */
    x = kv(sf, r, x, y, receiver ? ls_tui_is_square() ? "" : "CARRIER" : car.key, receiver ? receiver : car.word,
           receiver ? warn : car.lit ? good : dim);
    if (open && ((s_blink / 12) & 1))
        tui_put_char(sf, r, x - 2, y, LS_TUI_SHADE_FULL, good);
    if (ls_tui_is_square()) snprintf(buf, sizeof(buf), "%lu kB/s", (unsigned long)FM.iq_bytes_sec / 1000);
    else snprintf(buf, sizeof(buf), "%lu B/s", (unsigned long)FM.iq_bytes_sec);
    if (!receiver || !ls_tui_is_square()) x = kv(sf, r, x, y, "IQ", buf, val);
    if (wide) draw_extra(sf, r, x, y, true);
    y++;

    /* The bar, then the squelch's gate under it while there is a row for it. */
    if (y <= last) {
        draw_level(sf, r, x0, y, iw, kind, open, y + 1 <= last && mode_has_squelch());
        y += 2;
    }
    if (FM.lr_iq_active) {
        char loss[80];
        LS_SNPRINTF(t_scr_fm_lr_iq_lost_lu, loss, sizeof(loss), "%s IQ lost >=%lu gaps %lu audio %lu",
            FM.lr_sx ? "SX 1-BIT" : "LR", (unsigned long)FM.lr_lost_pairs, (unsigned long)FM.lr_gaps,
            (unsigned long)FM.lr_audio_drops);
        /* The gate's row is available in the compact landscape VFO too. */
        tui_put_str(sf, r, x0, last, loss, dim);
    } else if (!wide && y <= last) draw_extra(sf, r, x0, y, true);
}

/* The codeword tape: rx_panels/rx_tape.c, shared with the RADIO head. */
static EXT_RAM_BSS_ATTR rx_tape_t s_tape;
static void tape_sample(void) { const pager_counts_t pc = pager_counts(); rx_tape_sample(&s_tape, &pc); }
static void draw_tape(tui_surface *sf, tui_rect a)
{
    const pager_counts_t pc = pager_counts();
    rx_tape_draw(&s_tape, &pc, sf, a);
}

/* The pages list, and the page behind it. */

/* The list and its selection: rx_panels/rx_pages.c, shared with the RADIO
   head. This screen's source is the FM ring, the chip's pages or ACARS. */
static rx_pages_t s_pv;
static int page_count(void);
static const fm_page_t *page_at(int i);
static const rx_pages_src_t FM_PAGES = { .count = page_count, .at = page_at };

/* Newest first, which is the order the list shows and the order a selection
   index means. */
static const acars_msg_out_t *acars_at(int i)
{
    const acars_state_t *state = acars_app_state();
    if (i < 0 || i >= state->msg_count || i >= ACARS_MSG_LOG_MAX) return NULL;
    return &state->msgs[(state->msg_head - 1 - i + 2 * ACARS_MSG_LOG_MAX) % ACARS_MSG_LOG_MAX];
}

static const fm_page_t *page_at(int i)
{
    if (FM.mode == FM_MODE_ACARS) {
        static EXT_RAM_BSS_ATTR fm_page_t one;
        const acars_msg_out_t *msg = acars_at(i);
        if (!msg) return NULL;
        memset(&one, 0, sizeof(one));
        one.ts_us = msg->ts_us;
        return &one;
    }
    if (s_lora_pager) {
        /* The chip's pages, newest first already, in the receiver's shape.
           One at a time: every caller is done with a page before the next. */
        EXT_RAM_BSS_ATTR static fm_page_t one;
        if (i < 0 || i >= s_field.page_log_count) return NULL;
        const ls_field_page_t *p = &s_field.page_log[i];
        memset(&one, 0, sizeof(one));
        one.ts_us = p->ts_us;
        one.address = p->address;
        one.function = p->function;
        one.protocol = FM_PAGE_PROTOCOL_POCSAG;
        one.type = p->type;
        one.baud = p->baud;
        snprintf(one.text, sizeof(one.text), "%s", p->text);
        return &one;
    }
    if (i < 0 || i >= (int)FM.page_count || i >= FM_PAGE_LOG_MAX) return NULL;
    const int idx = (FM.page_head - 1 - i + 2 * FM_PAGE_LOG_MAX) % FM_PAGE_LOG_MAX;
    return &FM.pages[idx];
}

static int page_count(void)
{
    if (FM.mode == FM_MODE_ACARS) return acars_app_state()->msg_count;
    if (s_lora_pager) return s_field.page_log_count;
    int n = (int)FM.page_count;
    if (n > FM_PAGE_LOG_MAX) n = FM_PAGE_LOG_MAX;
    return n;
}

/* TRAFFIC: the pages this screen has seen, under the list while it has
   room. Every mark is a decoded page: the pager's LCD shows the newest, its
   lamp lights for three seconds when one lands, the timeline is arrivals
   per minute over the last half hour and the RICs are counted as they come.
   Nothing moves until a page arrives except the timeline sliding with the
   clock. The ring holds sixteen; arrivals are tallied here as they appear in
   it, so the tally covers this boot while the pager page was drawn. */
#define TRAFFIC_ARRIVALS 256
#define TRAFFIC_RICS     12
#define TRAFFIC_WIN_S    (30 * 60)
typedef struct { int64_t ts; char type; } traffic_hit_t;
typedef struct { uint32_t ric; uint16_t n; char type; int64_t last; } traffic_ric_t;
static EXT_RAM_BSS_ATTR traffic_hit_t s_tr_hit[TRAFFIC_ARRIVALS];
static EXT_RAM_BSS_ATTR traffic_ric_t s_tr_ric[TRAFFIC_RICS];
static int s_tr_nhit, s_tr_head, s_tr_nric;
static uint32_t s_tr_total, s_tr_alpha, s_tr_num, s_tr_tone, s_tr_b512, s_tr_b1200, s_tr_b2400;
static int64_t s_tr_seen_ts = -1;  /* the newest page already tallied */
static uint32_t s_tr_seen_ric;

static void traffic_take(void)
{
    const int n = page_count();
    /* New pages are the ones above the last tallied one; when it has left
       the ring (or the ring was cleared) every page there is new. */
    int fresh = n;
    for (int i = 0; i < n; i++) {
        const fm_page_t *pg = page_at(i);
        if (pg && pg->ts_us == s_tr_seen_ts && pg->address == s_tr_seen_ric) { fresh = i; break; }
    }
    /* Oldest first, so the tally reads in arrival order. */
    for (int i = fresh - 1; i >= 0; i--) {
        const fm_page_t *pg = page_at(i);
        if (!pg) continue;
        s_tr_seen_ts = pg->ts_us;
        s_tr_seen_ric = pg->address;
        s_tr_total++;
        const char t = pg->type ? pg->type : '?';
        if (t == 'A') s_tr_alpha++; else if (t == 'N') s_tr_num++; else if (t == 'T') s_tr_tone++;
        if (pg->baud == 512) s_tr_b512++; else if (pg->baud == 1200) s_tr_b1200++; else if (pg->baud == 2400) s_tr_b2400++;
        s_tr_hit[s_tr_head] = (traffic_hit_t){ pg->ts_us, t };
        s_tr_head = (s_tr_head + 1) % TRAFFIC_ARRIVALS;
        if (s_tr_nhit < TRAFFIC_ARRIVALS) s_tr_nhit++;
        int k = 0;
        while (k < s_tr_nric && s_tr_ric[k].ric != pg->address) k++;
        if (k == s_tr_nric) {
            if (s_tr_nric < TRAFFIC_RICS) s_tr_nric++;
            else {                  /* full: the quietest, oldest goes */
                k = 0;
                for (int j = 1; j < TRAFFIC_RICS; j++)
                    if (s_tr_ric[j].n < s_tr_ric[k].n || (s_tr_ric[j].n == s_tr_ric[k].n && s_tr_ric[j].last < s_tr_ric[k].last)) k = j;
            }
            s_tr_ric[k] = (traffic_ric_t){ pg->address, 0, t, 0 };
        }
        s_tr_ric[k].n++;
        s_tr_ric[k].type = t;
        s_tr_ric[k].last = pg->ts_us;
    }
}

static uint8_t type_hue(char t)
{
    return t == 'A' ? TUI_GREEN : t == 'N' ? TUI_YELLOW : t == 'T' ? TUI_MAGENTA : TUI_RED;
}

/* The pager, drawn in oblique: 22 columns by 8 rows, its top face and
   right side a cell deep. */
static void traffic_pager(tui_surface *sf, tui_rect clip, int x, int y, const fm_page_t *pg, bool lamp)
{
    static const char *const ART[8] = {
        " ____________________",
        "/___________________/|",
        "| .---------------. ||",
        "| |               | ||",
        "| |               | ||",
        "| '---------------' ||",
        "|  [<]   (o)   [>]  ||",
        "'-------------------'/",
    };
    const uint8_t edge = TUI_ATTR(TUI_CYAN, TUI_BLACK), top_face = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t side = TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK), glass = TUI_ATTR(TUI_GREEN, TUI_BLACK);
    const uint8_t lcd = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK), key = TUI_ATTR(TUI_YELLOW, TUI_BLACK);
    for (int i = 0; i < 8; i++) tui_put_str(sf, clip, x, y + i, ART[i], i < 2 ? top_face : edge);
    for (int i = 1; i < 8; i++) tui_put_char(sf, clip, x + 21, y + i, i == 7 ? '/' : '|', side);
    tui_put_str(sf, clip, x + 2, y + 2, ".---------------.", glass);
    tui_put_str(sf, clip, x + 2, y + 5, "'---------------'", glass);
    for (int i = 3; i <= 4; i++) {
        tui_put_char(sf, clip, x + 2, y + i, '|', glass);
        tui_put_char(sf, clip, x + 18, y + i, '|', glass);
    }
    tui_put_str(sf, clip, x + 3, y + 6, "[<]", key);
    tui_put_str(sf, clip, x + 15, y + 6, "[>]", key);
    tui_put_char(sf, clip, x + 10, y + 6, lamp ? '*' : 'o',
                 lamp ? TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_FAINT);
    char l1[16], l2[16];
    if (pg) {
        snprintf(l1, sizeof(l1), "%-9lu %c", (unsigned long)pg->address, pg->type ? pg->type : '?');
        snprintf(l2, sizeof(l2), "%-13.13s", pg->text);
    } else {
        snprintf(l1, sizeof(l1), "---------");
        snprintf(l2, sizeof(l2), "NO PAGES YET");
    }
    tui_put_str(sf, clip, x + 4, y + 3, l1, pg ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_FAINT);
    tui_put_str(sf, clip, x + 4, y + 4, l2, pg ? lcd : LS_ATTR_FAINT);
}

static void draw_traffic(tui_surface *sf, tui_rect r)
{
    ls_panel_box(sf, r, "TRAFFIC", TUI_YELLOW);
    const int64_t now = esp_timer_get_time();
    const fm_page_t *top = page_count() ? page_at(0) : NULL;
    const bool lamp = top && now - top->ts_us < 3000000;
    const int x = r.x + 2, w = r.w - 4;
    int y = r.y + 1;
    char t[64];

    /* The pager and, beside it, what came. */
    traffic_pager(sf, r, x, y, top, lamp);
    const int sx = x + 25, sw = r.x + r.w - 2 - sx;
    if (sw >= 14) {
        snprintf(t, sizeof(t), "%lu", (unsigned long)s_tr_total);
        tui_put_str(sf, r, sx, y + 1, "PAGES", LS_ATTR_DIM);
        tui_put_str(sf, r, sx + 7, y + 1, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        snprintf(t, sizeof(t), "%d", s_tr_nric);
        tui_put_str(sf, r, sx, y + 2, "RICS", LS_ATTR_DIM);
        tui_put_str(sf, r, sx + 7, y + 2, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        static const char TY[3] = { 'A', 'N', 'T' };
        const uint32_t tn[3] = { s_tr_alpha, s_tr_num, s_tr_tone };
        int cx = sx;
        for (int i = 0; i < 3; i++) {
            snprintf(t, sizeof(t), "%c%lu ", TY[i], (unsigned long)tn[i]);
            tui_put_str(sf, r, cx, y + 4, t, TUI_ATTR(type_hue(TY[i]) | (tn[i] ? TUI_BRIGHT : 0), TUI_BLACK));
            cx += (int)strlen(t);
        }
        snprintf(t, sizeof(t), "%lu/%lu/%lu bd", (unsigned long)s_tr_b512, (unsigned long)s_tr_b1200,
                 (unsigned long)s_tr_b2400);
        tui_put_str(sf, r, sx, y + 5, "512/1200/2400", LS_ATTR_FAINT);
        tui_put_str(sf, r, sx, y + 6, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
        if (top) {
            const long ago = (long)((now - top->ts_us) / 1000000);
            if (ago < 60) snprintf(t, sizeof(t), "last %lds ago", ago);
            else if (ago < 3600) snprintf(t, sizeof(t), "last %ldm ago", ago / 60);
            else snprintf(t, sizeof(t), "last %ldh ago", ago / 3600);
        } else snprintf(t, sizeof(t), "waiting");
        tui_put_str(sf, r, sx, y + 7, t, lamp ? TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    }
    y += 9;

    /* Arrivals per slice of the last half hour, two braille rows tall. */
    if (y + 2 < r.y + r.h - 1 && w >= 20) {
        snprintf(t, sizeof(t), " PAGES / LAST 30 MIN ");
        tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        enum { MAXB = 256 };
        static EXT_RAM_BSS_ATTR uint8_t cnt[MAXB];
        static EXT_RAM_BSS_ATTR char ty[MAXB];
        const int bins = w * 2 > MAXB ? MAXB : w * 2;
        memset(cnt, 0, sizeof(cnt));
        memset(ty, 0, sizeof(ty));
        for (int i = 0; i < s_tr_nhit; i++) {
            const traffic_hit_t *h = &s_tr_hit[(s_tr_head - 1 - i + TRAFFIC_ARRIVALS) % TRAFFIC_ARRIVALS];
            const int64_t age = (now - h->ts) / 1000000;
            if (age < 0 || age >= TRAFFIC_WIN_S) continue;
            const int b = bins - 1 - (int)(age * bins / TRAFFIC_WIN_S);
            if (cnt[b] < 255) cnt[b]++;
            if (!ty[b]) ty[b] = h->type;
        }
        int peak = 1;
        for (int b = 0; b < bins; b++) if (cnt[b] > peak) peak = cnt[b];
        for (int c = 0; c < bins / 2; c++) {
            unsigned hi = 0, lo = 0;
            char tc = 0;
            for (int half = 0; half < 2; half++) {
                const int b = c * 2 + half, n = cnt[b];
                if (!n) continue;
                if (!tc) tc = ty[b];
                int lv = 1 + (n - 1) * 7 / (peak > 1 ? peak - 1 : 1);
                if (lv > 8) lv = 8;
                for (int k = 0; k < lv; k++) {
                    if (k < 4) lo |= ls_braille_dot((unsigned)k, half);
                    else hi |= ls_braille_dot((unsigned)(k - 4), half);
                }
            }
            const uint8_t at = TUI_ATTR(type_hue(tc) | TUI_BRIGHT, TUI_BLACK);
            if (hi) ls_braille_put(sf, r, x + c, y, (int16_t)(0x2800 | hi), at);
            if (lo) ls_braille_put(sf, r, x + c, y + 1, (int16_t)(0x2800 | lo), at);
            else tui_put_char(sf, r, x + c, y + 1, '_', LS_ATTR_FAINT);
        }
        y += 2;
        for (int c = 0; c < w; c++)
            tui_put_char(sf, r, x + c, y, c % 10 == 0 ? '+' : '-', TUI_ATTR(TUI_BLUE, TUI_BLACK));
        tui_put_str(sf, r, x, y, "-30m", LS_ATTR_DIM);
        tui_put_str(sf, r, x + w / 2 - 2, y, "-15m", LS_ATTR_DIM);
        tui_put_str(sf, r, x + w - 3, y, "now", LS_ATTR_DIM);
        y += 2;
    }

    /* Who is paged most: RIC, a line meter of its share, the last type. */
    if (y + 1 < r.y + r.h - 1 && w >= 30) {
        tui_put_str(sf, r, x, y++, "BUSIEST RICS", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        int order[TRAFFIC_RICS];
        for (int i = 0; i < s_tr_nric; i++) order[i] = i;
        for (int i = 1; i < s_tr_nric; i++) {
            const int v = order[i];
            int j = i;
            while (j > 0 && s_tr_ric[order[j - 1]].n < s_tr_ric[v].n) { order[j] = order[j - 1]; j--; }
            order[j] = v;
        }
        const int most = s_tr_nric ? s_tr_ric[order[0]].n : 1;
        if (!s_tr_nric) tui_put_str(sf, r, x, y, "none yet: each RIC lands here as it is paged", LS_ATTR_FAINT);
        for (int i = 0; i < s_tr_nric && y < r.y + r.h - 1; i++, y++) {
            const traffic_ric_t *q = &s_tr_ric[order[i]];
            const uint8_t hue = type_hue(q->type);
            snprintf(t, sizeof(t), "%-9lu", (unsigned long)q->ric);
            tui_put_str(sf, r, x, y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
            const int mw = w - 18;
            tui_put_char(sf, r, x + 10, y, '[', LS_ATTR_FAINT);
            const int lit = (int)((long)q->n * mw / most);
            for (int k = 0; k < mw; k++)
                tui_put_char(sf, r, x + 11 + k, y, k < lit ? '=' : '.',
                             k < lit ? TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(hue, TUI_BLACK));
            tui_put_char(sf, r, x + 11 + mw, y, ']', LS_ATTR_FAINT);
            snprintf(t, sizeof(t), "%3u%c", (unsigned)q->n, q->type);
            tui_put_str(sf, r, x + w - 4, y, t, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        }
    }
}

/* Who has the SDR while FM waits for it, and the key that frees it. A page
   list that only said "listening..." while RF SURVEY held the RTL-SDR read
   as a dead receiver (user report, 3.2.1). */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n);
void ls_radios_open(void);
static const char *s_held_id;          /* the dongle another app holds, NULL when none */
static char s_held_app[24];
static tui_rect s_free;                /* the STOP key under the list */
static bool sdr_held(char *out, size_t n)
{
    s_held_id = NULL;
    ls_iq_control_status_t st;
    fm_get_receiver_status(&st);
    if (s_lora_pager || st.receiver_streaming || st.receiver_error != LS_RADIO_ERR_BUSY) return false;
    static const char *const ids[2] = { LS_RADIO_ENDPOINT_RTL_USB, LS_RADIO_ENDPOINT_HACKRF_USB };
    for (int i = 0; i < 2; i++) {
        if (!ls_radios_holder(ids[i], s_held_app, sizeof(s_held_app))) continue;
        s_held_id = ids[i];
        snprintf(out, n, "%s has the %s", s_held_app, i ? "HackRF" : "RTL-SDR");
        return true;
    }
    return false;
}
/* The key under "listening...": RADIOS, where the holder's STOP is. */
static void draw_free(tui_surface *sf, tui_rect list)
{
    s_free = tui_rect_make(0, 0, 0, 0);
    if (!s_held_id || list.h < 9 || list.w < 24) return;
    char t[40];
    snprintf(t, sizeof(t), " RADIOS: STOP %.12s  x ", s_held_app);
    const int w = (int)strlen(t) + 2;
    const tui_rect b = tui_rect_make(list.x + 2, list.y + 5, w, 3);
    tui_box(sf, b, NULL, TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    tui_put_str(sf, b, b.x + 1, b.y + 1, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    s_free = b;
}
static bool free_sdr(void)
{
    if (!s_held_id) return false;
    ls_radios_open();
    return true;
}

/* POCSAG and FLEX keep the page log; the other modes on this tab draw their own. */
static bool pager_page(void)
{
    return s_lora_pager || FM.mode == FM_MODE_POCSAG || FM.mode == FM_MODE_FLEX;
}

/* The square face's decoder pages. Without a receiver, or with another app on
   it, the key that fixes it goes under what was heard already. */
static tui_rect s_pick_key;
static bool s_sq_dead;
static tui_rect square_fix(tui_surface *sf, tui_rect a)
{
    char why[64];
    const char *gone = square_gone();
    s_sq_dead = gone || sdr_held(why, sizeof(why));
    if (!s_sq_dead) return a;
    const int h = page_count() || FM.mode == FM_MODE_SAME || FM.mode == FM_MODE_AIS || FM.mode == FM_MODE_APRS ? 4 : 7;
    const tui_rect k = tui_rect_make(a.x + 1, a.y + a.h - h, a.w - 2, h);
    if (gone) { s_pick_key = k; ls_sq_key(sf, k, "PICK RADIO", gone, TUI_GREEN, true); }
    else { s_free = k; ls_sq_key(sf, k, "FREE THE RADIO", why, TUI_YELLOW, true); }
    a.h -= h;
    return a;
}
static void draw_pages_square(tui_surface *sf, tui_rect a)
{
    const pager_counts_t pc = pager_counts();
    const bool flex_sdr = FM.mode == FM_MODE_FLEX && ls_rsel_saved(LS_RSEL_PAGER) == LS_RSEL_LORA && !lora_iq();
    rx_pages_square(&s_pv, &FM_PAGES, &s_tape, s_sq_dead ? NULL : &pc, sf, a, flex_sdr ? "FLEX needs an SDR" : NULL);
}

/* Which radio reads the pages and how it is doing, over the list: without it
   a list that stands still could be a quiet channel or a deaf receiver. */
static void pages_state(tui_surface *sf, tui_rect r)
{
    char box[40], t[64], why[64];
    if (s_lora_pager) snprintf(box, sizeof(box), "DECODED PAGES / %s", ls_rsel_name(LS_RSEL_LORA));
    else snprintf(box, sizeof(box), "DECODED PAGES");
    tui_put_str(sf, r, r.x, r.y, box, FK_A(TUI_CYAN));
    const pager_counts_t c = pager_counts();
    uint8_t at = LS_ATTR_DIM;
    if (sdr_held(why, sizeof(why))) { snprintf(t, sizeof(t), "%s", why); at = FK_B(TUI_YELLOW); }
    else if (!c.on) return;
    else if (c.chip) snprintf(t, sizeof(t), "%lu pg  %lu rx", (unsigned long)c.pages, (unsigned long)c.heard);
    else {
        snprintf(t, sizeof(t), "%lu pg  %lu err  %s", (unsigned long)c.pages, (unsigned long)c.errs, c.sync ? "SYNC" : "no sync");
        if (c.sync) at = FK_B(TUI_GREEN);
    }
    const int room = r.w - (int)strlen(box) - 2;
    if (room > 8) { if ((int)strlen(t) > room) t[room] = 0; tui_put_str(sf, r, r.x + r.w - (int)strlen(t), r.y, t, at); }
}

static void draw_pages(tui_surface *sf, tui_rect whole)
{
    rx_pages_refind(&s_pv, &FM_PAGES);
    traffic_take();
    tape_sample();
    /* Once something came: every page by time with its whole text. The tape
       and the empty list below are what there is to see before that. */
    ls_pager_take(page_count(), page_at);
    tui_rect log = whole;
    if (whole.h >= 14) { log.y++; log.h--; }
    if (!s_pv.open && ls_pager_draw(sf, log)) {
        if (log.h < whole.h) pages_state(sf, whole);
        if (!ls_tui_is_square()) s_free = tui_rect_make(0, 0, 0, 0);     /* there the key under the pages keeps its place */
        s_pv.list = s_pv.back = tui_rect_make(0, -1, 0, 0);
        memset(s_pv.hit, 0, sizeof(s_pv.hit));
        return;
    }
    if (ls_tui_is_square()) { draw_pages_square(sf, whole); return; }

    s_pv.list = tui_rect_make(0, -1, 0, 0);
    s_pv.back = tui_rect_make(0, -1, 0, 0);
    s_pv.can_full = true;
    whole.h -= rx_pages_controls(&s_pv, &FM_PAGES, sf, whole);

    /* The full view takes the whole pane. It is one message and it
       wants the width and the height; the tape above it answers a different
       question and can wait. */
    if (s_pv.open) {
        rx_pages_detail(&s_pv, &FM_PAGES, sf, whole);
        return;
    }

    /* The stream takes the top third, the pages the rest. Below about
       fourteen rows there is only room for one of them, and it is the pages:
       a decoded page is the answer and the tape is the working. FULL (Z)
       gives the list the whole pane: no tape, no TRAFFIC. */
    tui_rect area = whole;
    if (!s_pv.full && whole.h >= 14) {
        int th = whole.h / 3;
        if (th < 6)  th = 6;
        if (th > 10) th = 10;
        draw_tape(sf, tui_rect_make(whole.x, whole.y, whole.w, th));
        area = tui_rect_make(whole.x, whole.y + th, whole.w, whole.h - th);
    }

    char box[40], why[64];
    if (s_lora_pager) snprintf(box, sizeof(box), "DECODED PAGES / %s", ls_rsel_name(LS_RSEL_LORA));
    else snprintf(box, sizeof(box), "DECODED PAGES");
    /* FLEX with the chip chosen: the chip reads POCSAG only, so FLEX
       stays on the SDR, and says so rather than looking deaf. */
    const bool flex_sdr = FM.mode == FM_MODE_FLEX && ls_rsel_saved(LS_RSEL_PAGER) == LS_RSEL_LORA &&
                          !lora_iq();
    if (flex_sdr) LS_SNPRINTF(t_scr_fm_flex_needs_an_sdr, why, sizeof(why), "FLEX needs an SDR; the %s reads POCSAG",
                           ls_rsel_name(LS_RSEL_LORA));
    const char *empty = flex_sdr ? why : sdr_held(why, sizeof(why)) ? why : NULL;
    /* Tall enough: the list takes the rows its pages need (and keeps at
       least four of them), TRAFFIC the rest. A full list still leaves
       TRAFFIC its pager and timeline. */
    if (!s_pv.full && area.h >= 26 && area.w >= 44) {
        const int n = page_count();
        int need = 3 + (n ? n : 2) * rx_pages_row_h();
        /* The list keeps room for four pages before TRAFFIC gets any: the
           pages are what the screen is for, the pager art is the extra. */
        const int min_list = 3 + 4 * rx_pages_row_h();
        if (n >= 2 && need < min_list) need = min_list;
        int th = area.h - need;
        if (th > 22) th = 22;
        if (th >= 14) {
            rx_pages_list(&s_pv, &FM_PAGES, sf, tui_rect_make(area.x, area.y, area.w, area.h - th), box, empty);
            if (!page_count()) draw_free(sf, tui_rect_make(area.x, area.y, area.w, area.h - th));
            draw_traffic(sf, tui_rect_make(area.x, area.y + area.h - th, area.w, th));
            return;
        }
    }
    rx_pages_list(&s_pv, &FM_PAGES, sf, area, box, empty);
    if (!page_count()) draw_free(sf, area);
}

/* The square VFO page: the dial, the plot under it and what the plot's left
   edge and width are; with no receiver, the key that picks one. */
static tui_rect s_dial, s_scope_plot, s_mark_key, s_spectrum_freq;
static int s_picture_bottom;
static EXT_RAM_BSS_ATTR ls_rf_panel_t tray;
static bool s_live_face;
static ls_scope_t s_hf_view;
static int s_hf_div = 1;
static tui_rect s_hf_arrow;
static uint32_t s_scope_left, s_scope_span;

static void draw_sweep(tui_surface *sf, tui_rect area)
{
    ls_ink_keep(area);              /* a scope stays on black in any scheme */
    ls_wf_note_full_view();
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump();

    const char *why = ls_wf_idle_reason();
    /* Keep HOLD reachable while the shared display is paused. */
    s_pick_key = tui_rect_make(0, -1, 0, 0);
    if (square_gone() || (ls_tui_is_square() && s_lora_pager && ls_rsel_sdr_missing(fm_job()) != LS_RSEL_SDR_HERE)) {
        /* What was heard last, dated, over the key that fixes it. */
        const bool had = ls_sq_band_last(sf, tui_rect_make(area.x, area.y, area.w, area.h - 7));
        s_pick_key = tui_rect_make(area.x + 1, had ? area.y + area.h - 6 : area.y + 1, area.w - 2, had ? 5 : area.h - 2);
        ls_sq_key(sf, s_pick_key, "PICK RADIO", square_need(), TUI_GREEN, true);
        return;
    }
    if (why && !ls_wf_cfg()->paused && ls_tui_is_square()) {
        char line[40];
        if (FM.mode == FM_MODE_SCAN && FM.scan_tunes > 0)
            snprintf(line, sizeof(line), ls_tr("sweeping: tune %d of %d"), FM.scan_idx + 1, FM.scan_tunes);
        else snprintf(line, sizeof(line), "%s", why);
        tui_put_str(sf, area, area.x + 2, area.y + 1, line, LS_ATTR_DIM);
        if (receiver_text()) {
            s_pick_key = tui_rect_make(area.x + 1, area.y + area.h - 6, area.w - 2, 5);
            ls_sq_key(sf, s_pick_key, "PICK RADIO", NULL, TUI_GREEN, true);
        }
        return;
    }
    if (why && !ls_wf_cfg()->paused) {
        ls_panel_box(sf, area, "SWEEP", TUI_CYAN);
        tui_put_str(sf, area, area.x + 2, area.y + 2, why,
                    LS_ATTR_DIM);
        /* Where the first row is, when one is coming. A sweep of
           VHF land takes eleven seconds before it has a row to show, and
           "waiting for the receiver" alone reads the same as a receiver that
           is not there. */
        char line[48];
        if (FM.mode == FM_MODE_SCAN && FM.scan_tunes > 0)
            LS_SNPRINTF(t_scr_fm_sweeping_tune_d_of, line, sizeof(line), "sweeping: tune %d of %d",
                     FM.scan_idx + 1, FM.scan_tunes);
        else
            snprintf(line, sizeof(line), "%s", ls_tui_is_square() ? "" : ls_tui_is_wide() && ls_tui_keys_shown() ? "W starts the band sweep" : "Tap RUN SWEEP to start");
        tui_put_str(sf, area, area.x + 2, area.y + 4, line, LS_ATTR_DIM);
        return;
    }
    if (!ls_tui_compact()) ls_wf_scope(FM.mode == FM_MODE_SCAN ? 0 : FM.freq_hz, tune_step_hz(), s_picture_bottom);
    const sig_kind_t kind = sig_kind();
    const carrier_t carrier = carrier_state(kind);
    const ls_wf_header_t header = {
        .dial_hz = FM.freq_hz, .mode = mode_word(), .dial_hit = &s_spectrum_freq,
        .level_pct = kind == SIG_NONE ? 0 : (int)(sig_level(kind) * 100 + 0.5f),
        .level_colour = carrier.open ? TUI_GREEN : TUI_YELLOW,
    };
    if (!tray.enabled) {
        ls_wf_draw_header(sf, area, &header);
        return;
    }
    s_falls.plot = ls_wf_draw_live(sf, area, &header, false);
    s_falls.bar.h=s_falls.n=0;
    if (ls_wf_pending()) {
        const uint32_t at=ls_wf_pending();
        char text[16];
        snprintf(text,sizeof(text),"%u.%06u",(unsigned)(at/1000000),(unsigned)(at%1000000));
        uint32_t left, width;
        const bool arrow_right = ls_wf_window(&left, &width) && FM.freq_hz >= (uint64_t)left + width;
        /* Keep the return arrow and its mute status clear of TUNE. */
        s_falls.bar=tui_rect_make(arrow_right ? area.x+1 : area.x+area.w-16,area.y+1,15,4);
        s_falls.k[0]=(ls_sq_key_t){"TUNE",TUI_GREEN,true,'y',NULL};
        s_falls.n=1;
        ls_sq_key(sf,s_falls.bar,"TUNE",text,TUI_GREEN,true);
        s_mark_key=s_falls.bar;
    }
    s_live_face=ls_tui_is_square();
}

/* ACARS on the square glass: each message under its aircraft, tapped open. */
static ls_sq_list_t s_acars;
static uint8_t acars_hue(const acars_msg_out_t *m)
{
    static const uint8_t HUE[] = { TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA };
    return HUE[((uint8_t)m->label[0] + (uint8_t)m->label[1]) & 3];
}
static void acars_row(int i, ls_sq_row_t *w)
{
    const acars_msg_out_t *m = acars_at(i);
    w->km = -1; w->brg = 0; w->kind = "message";
    w->name[0] = w->right[0] = w->line[0] = 0;
    if (!m) return;
    char ago[16];
    ls_sq_ago(m->ts_us, ago, sizeof(ago));
    w->hue = acars_hue(m);
    snprintf(w->name, sizeof(w->name), "%s", m->reg);
    snprintf(w->right, sizeof(w->right), "%s  %s", m->label, ago);
    snprintf(w->line, sizeof(w->line), "%.150s", m->text[0] ? m->text : "(no words)");
}
static void draw_acars_square(tui_surface *sf, tui_rect a)
{
    const acars_state_t *st = acars_app_state();
    char b[40], good[40];
    if (s_pv.open) {
        const acars_msg_out_t *m = s_pv.missing ? NULL : acars_at(s_pv.sel);
        if (!m) { s_pv.open = false; return; }
        ls_sq_kv_t kv[4] = { { "HEARD", TUI_WHITE, "" }, { "LABEL", acars_hue(m), "" }, { "BLOCK", TUI_WHITE, "" }, { "DAMAGED", TUI_RED, "" } };
        ls_sq_ago(m->ts_us, kv[0].v, sizeof(kv[0].v));
        snprintf(kv[1].v, sizeof(kv[1].v), "%s", m->label);
        snprintf(kv[2].v, sizeof(kv[2].v), "%c", m->block_id > 32 ? m->block_id : '-');
        if (m->parity_errors) snprintf(kv[3].v, sizeof(kv[3].v), "%d characters", m->parity_errors);
        snprintf(b, sizeof(b), "AIRCRAFT %s", m->reg);
        ls_sq_open_draw(&s_acars, sf, a, b, acars_hue(m), kv, 4, m->text, s_pv.sel, page_count());
        return;
    }
    /* On a VDL2 channel most frames carry no message: who is on the link. */
    if (FM.freq_hz >= 136600000u && FM.freq_hz <= 137000000u && a.h >= 16) {
        const int used = ls_vdl2_draw(sf, tui_rect_make(a.x, a.y, a.w, a.h * 2 / 5));
        if (used) { a.y += used + 1; a.h -= used + 1; }
    }
    snprintf(b, sizeof(b), "%d %s", page_count(), page_count() == 1 ? "message" : "messages");
    snprintf(good, sizeof(good), "%lu good  %lu bad", (unsigned long)st->n_delivered, (unsigned long)st->n_bad_crc);
    ls_sq_list_draw(&s_acars, sf, a, b, good, TUI_CYAN, page_count(), acars_row, "no message yet");
}
static bool acars_square_touch(int col, int row)
{
    const int hit = s_pv.open ? ls_sq_open_hit(&s_acars, col, row) : ls_sq_list_hit(&s_acars, col, row);
    if (s_pv.open) { if (!hit) s_pv.open = false; else if (hit < 2) rx_pages_move(&s_pv, &FM_PAGES, hit); }
    else if (hit >= 0) { s_pv.sel = hit; s_pv.missing = false; s_pv.open = true; }
    return true;
}

/* What a message is about, from its label. */
static const char *acars_about(const char *l)
{
    static const char *const A[][2] = {
        { "Q0", "link test" }, { "H1", "flight computer" }, { "SA", "link status" }, { "QP", "left the gate" }, { "QQ", "took off" },
        { "QR", "landed" }, { "QS", "at the gate" }, { "5U", "weather request" }, { "5Z", "airline message" }, { "_d", "acknowledged" },
    };
    for (unsigned i = 0; i < sizeof(A) / sizeof(A[0]); i++) if (!strcmp(A[i][0], l)) return A[i][1];
    return NULL;
}
/* A teleprinter roll: each message torn off under the last, the aircraft and
   its flight first, then what it said. */
static void draw_acars(tui_surface *sf, tui_rect area)
{
    rx_pages_refind(&s_pv, &FM_PAGES);
    if (ls_tui_is_square()) { draw_acars_square(sf, area); return; }
    char buf[96], fl[12];
    const acars_state_t *state = acars_app_state();
    s_pv.list = s_pv.back = tui_rect_make(0, -1, 0, 0);
    area.h -= rx_pages_controls(&s_pv, &FM_PAGES, sf, area);
    const tui_rect in = fk_glass(sf, area, s_pv.open ? "MESSAGE" : "AIRCRAFT MESSAGES");
    static EXT_RAM_BSS_ATTR char wrap[16][96];
    const int64_t now = esp_timer_get_time();
    if (s_pv.open) {
        const acars_msg_out_t *m = s_pv.missing ? NULL : acars_at(s_pv.sel);
        s_pv.back = tui_rect_make(in.x, in.y + in.h - 3, in.w, 3);
        tui_box(sf, s_pv.back, ls_tr("BACK"), FK_B(TUI_CYAN));
        if (!m) { fk_put(sf, in, in.x, in.y, FK_B(TUI_YELLOW), "%s", ls_tr("that message is gone")); return; }
        acars_flight_from_text(m->text, fl, sizeof(fl));
        fk_put(sf, in, in.x, in.y, FK_B(TUI_WHITE), "%s", m->reg);
        if (fl[0]) fk_put(sf, in, in.x + 10, in.y, FK_B(TUI_YELLOW), "FLIGHT %s", fl);
        LS_SNPRINTF(t_scr_fm_s_label_s_block, buf, sizeof(buf), "LABEL %s  BLOCK %c", m->label, m->block_id ? m->block_id : '-');
        fk_put(sf, in, in.x, in.y + 1, FK_B(TUI_CYAN), "%s", buf);
        const char *about = acars_about(m->label);
        if (about) fk_right(sf, in, in.x + in.w, in.y + 1, FK_B(TUI_GREEN), about);
        tui_hline(sf, in, in.x, in.y + 2, in.w, '-', LS_ATTR_FAINT);
        const int lines = ls_wrap_text(m->text, in.w > 95 ? 95 : in.w, (char *)wrap, 96, 16);
        int y = in.y + 3;
        for (int i = 0; i < lines && y < s_pv.back.y - 1; ++i) fk_put(sf, in, in.x, y++, FK_B(TUI_WHITE), "%s", wrap[i]);
        if (y + 1 < s_pv.back.y) fk_put(sf, in, in.x, y + 1, m->parity_errors ? FK_A(TUI_YELLOW) : FK_A(TUI_GREEN), "check passed, %d character%s with bad parity", m->parity_errors, m->parity_errors == 1 ? "" : "s");
        return;
    }
    /* What was heard, and how much of it held together. */
    const unsigned long good = state->n_delivered, bad = state->n_bad_crc, sync = state->n_synced > good + bad ? state->n_synced : good + bad;
    if (sync) for (int x = 0; x < in.w; x++) {
        const unsigned long at = (unsigned long)x * sync / (unsigned long)in.w;
        tui_put_char(sf, in, in.x + x, in.y, at < good ? '=' : at < good + bad ? 'x' : '.', at < good ? FK_B(TUI_GREEN) : at < good + bad ? FK_B(TUI_RED) : LS_ATTR_DIM);
    } else tui_hline(sf, in, in.x, in.y, in.w, '.', LS_ATTR_FAINT);
    fk_put(sf, in, in.x, in.y + 1, FK_B(TUI_GREEN), "DELIVERED %lu", good);
    snprintf(buf, sizeof(buf), "BAD CRC %lu", bad);
    fk_mid(sf, in, in.y + 1, bad ? FK_B(TUI_RED) : LS_ATTR_DIM, buf);
    snprintf(buf, sizeof(buf), "SYNC %lu", (unsigned long)state->n_synced);
    fk_right(sf, in, in.x + in.w, in.y + 1, FK_A(TUI_CYAN), buf);
    /* rx_pages_at_row counts from the row under the list's top edge. */
    s_pv.list = tui_rect_make(in.x, in.y + 2, in.w, in.h - 2);
    /* On a VDL2 channel most frames carry no message: who is on the link. */
    if (FM.freq_hz >= 136600000u && FM.freq_hz <= 137000000u && in.h >= 16) {
        const int used = ls_vdl2_draw(sf, tui_rect_make(in.x, in.y + 3, in.w, in.h * 2 / 5));
        if (used) { s_pv.list.y += used + 1; s_pv.list.h -= used + 1; }
    }
    const int rh = s_pv.row_h > 0 ? s_pv.row_h : 5, rows = (s_pv.list.h - 1) / rh;
    if (s_pv.sel < s_pv.top) s_pv.top = s_pv.sel;
    if (s_pv.sel >= s_pv.top + rows) s_pv.top = s_pv.sel - rows + 1;
    if (s_pv.top < 0) s_pv.top = 0;
    if (!page_count()) {
        static const char *const ART[] = { "            __        ", "            \\  \\      ", " __     _____\\  \\____ ", " \\ \\___/  o o o o o  )", "  \\____         ____/ ", "           /  /       ", "          /__/        " };
        const int y = in.y + 3 + (in.h > 16 ? (in.h - 14) / 2 : 0);
        for (int i = 0; i < 7 && in.h > 12; i++) fk_mid(sf, in, y + i, FK_A(TUI_CYAN), ART[i]);
        snprintf(buf, sizeof(buf), "%s on %.3f MHz", ls_tr("no messages yet"), FM.freq_hz / 1e6);
        fk_mid(sf, in, in.h > 12 ? y + 8 : in.y + 3, FK_B(TUI_WHITE), buf);
    }
    for (int row = 0; row < rows; ++row) {
        const int index = s_pv.top + row, y = s_pv.list.y + 1 + row * rh;
        const acars_msg_out_t *m = acars_at(index);
        if (!m) break;
        const bool on = index == s_pv.sel;
        const uint8_t bg = on ? TUI_BLUE : TUI_BLACK;
        if (on) tui_fill(sf, tui_rect_make(in.x, y, in.w, 1), ' ', TUI_ATTR(TUI_WHITE, TUI_BLUE));
        fk_put(sf, in, in.x, y, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, bg), "-=>");
        int x = in.x + 4;
        x += fk_put(sf, in, x, y, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg), "%s", m->reg) + 1;
        acars_flight_from_text(m->text, fl, sizeof(fl));
        if (fl[0]) x += fk_put(sf, in, x, y, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, bg), "%s", fl) + 1;
        const char *about = acars_about(m->label);
        fk_put(sf, in, x, y, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, bg), "%s %s", m->label, about ? about : "");
        char age[16];
        fk_right(sf, in, in.x + in.w, y, TUI_ATTR(TUI_WHITE, bg), fk_span((uint32_t)ls_age_q((long)((now - m->ts_us) / 1000000)), age, sizeof(age)));
        const int lines = ls_wrap_text(m->text, in.w - 4 > 95 ? 95 : in.w - 4, (char *)wrap, 96, rh - 2 > 0 ? rh - 2 : 1);
        for (int i = 0; i < lines && i < rh - 1; ++i) fk_put(sf, in, in.x + 4, y + 1 + i, FK_A(TUI_WHITE), "%s", wrap[i]);
        if (rh >= 4) for (int k = 0; k < in.w; k += 2) tui_put_char(sf, in, in.x + k, y + rh - 1, '-', LS_ATTR_FAINT);
    }
}

/* SCANNER is the stored-channel scanner panel. RADIO is the radio itself,
   the button every app carries, on the control row above. */
static const ls_btn_t PAGES[] = {
    { "VFO",   NULL, '1', false, false },
    { "PAGER", NULL, '2', false, false },
    { "SPECTRUM", NULL, '3', false, false },
    { "SCANNER", NULL, '0', false, false },
};
#define N_PAGES ((int)(sizeof(PAGES) / sizeof(PAGES[0])))

/* PAGER decodes; the other three are true of any mode. Offering a tab that
   can only ever be empty is the kind of thing that makes a screen feel
   bigger than it is. */
static bool pager_mode(void)
{
    return FM.mode == FM_MODE_POCSAG || FM.mode == FM_MODE_FLEX || FM.mode == FM_MODE_SAME || FM.mode == FM_MODE_APRS || FM.mode == FM_MODE_AIS || FM.mode == FM_MODE_ACARS;
}

/* The broadcast extras' second page (fm_rds_view.c and friends): drawn,
   keyed and touched by their own files, never by the pager list. */
/* SSTV shows on LISTEN with the option on, and on AM while no channel scan
   is running (the scan's page is AM's otherwise). */
static bool sstv_page(void)
{
    if (!fm_bcast_opt(FM_BC_SSTV)) return false;
    if (FM.mode == FM_MODE_LISTEN) return true;
    if (FM.mode != FM_MODE_AM) return false;
    fm_air_status_t air;
    fm_air_status(&air);
    return air.preset == AIR_PRESET_OFF;
}
static void go_rx(int rx, uint32_t hz);
static bool own_page(void)
{
    return FM.mode == FM_MODE_WFM || FM.mode == FM_MODE_AM || sstv_page();
}
static const char *own_tab(void)
{
    if (sstv_page()) return "PICTURE";
    return FM.mode == FM_MODE_AM ? fm_air_tab() : "STATION";
}
static void own_draw(tui_surface *sf, tui_rect body)
{
    if (sstv_page()) { fm_sstv_draw(sf, body, FM.freq_hz, no_shortwave()); return; }
    if (FM.mode == FM_MODE_AM) fm_air_draw(sf, body);
    else if (!fm_stations_draw(sf, body)) fm_rds_draw(sf, body);
}
static bool own_key(ls_tk_t k, char ch)
{
    if (FM.mode == FM_MODE_WFM) return fm_stations_input(false, k, ch);
    return !sstv_page() && FM.mode == FM_MODE_AM && fm_air_key(k, ch);
}
static bool own_touch(int col, int row)
{
    uint32_t hz; bool usb;
    if (sstv_page()) {
        if (fm_sstv_touch(col, row, &hz, &usb)) go_rx(usb ? FM_RX_USB : FM_RX_NFM, hz);
        return true;
    }
    if (FM.mode == FM_MODE_AM) return fm_air_touch(col, row);
    if (FM.mode == FM_MODE_WFM) return fm_stations_input(true, col, row);
    return true;
}

static tui_rect s_bar;
/* The keyboard/keypad toggle, beside the view tabs at the screen's own
   bottom-right rather than up with MODE/BAND/LOCK: portrait's tab strip
   already lives there, and landscape's deck is the lowest thing FM draws
   even though its tabs sit at the top (see draw()). VFO only; empty,
   and untappable, on the other pages. */
static tui_rect s_kbd_btn;
/* Which page each drawn tab belongs to. The strip hides PAGER outside a pager
   mode, so the slot a thumb lands on is not the page index; without this map
   tapping RADIO acted on SPECTRUM and SPECTRUM acted on a hidden tab. */
static int      s_tab_page[N_PAGES];
static int      s_tab_count;
static tui_rect s_controls;
/* What each drawn control button does, in the order the bar drew them: the
   bar drops OPTIONS for a mode with nothing to set, so a slot is not an
   action until this says which. */
enum { CTL_MODE, CTL_BAND, CTL_VOLUME, CTL_SQUELCH, CTL_LOCK,
       CTL_RADIO, CTL_OPTIONS, CTL_CALLS, CTL_MUTE, CTL_HERE,
       CTL_MEMORY, CTL_NARROW, CTL_WIDEN, CTL__COUNT };
static uint8_t  s_ctl_id[CTL__COUNT];
/* HERE: stations near you from the data packs (ls_here.c); a tap tunes. */
static const ls_here_cfg_t HERE = { .kinds = LS_PK_FM | LS_PK_AIR | LS_PK_WX | LS_PK_MAR | LS_PK_BC,
                                    .hue = TUI_YELLOW };
static void here_open(void) { ls_here_open(&HERE); }
static int      s_ctl_n;
/* The VFO page's VOLUME, GAIN and SQUELCH steppers: one row, each value
   drawn once, inside the control that sets it. A tap on the left third steps
   down, the right third up, and the value in the middle opens exact entry. */
#define N_STEP 3
/* Landscape's TUNE row: the step and seek keys over the cards. */
#define TUNE_ROWS_WIDE 4
/* The mode strip and the FILTER keys under TUNE, where the last frame drew
   them: one key a mode, then narrower / the width / wider, then AGC. */
static tui_rect s_rx_key[FM_RX_COUNT];
static tui_rect s_flt_key[3];
static tui_rect s_agc_key;
/* Portrait: the strip's three rows and the filter's three. */
#define RX_STRIP_ROWS 6
static tui_rect s_quick_rect;
/* The band view: on the VFO page wherever there is room for it, and beside
   the glass rather than under it in landscape. */
static bool s_band_on, s_band_beside;
static bool s_mem_open;          /* the memories have the deck */
static void mem_toggle(void);
static tui_rect s_lcd_rect;
static tui_rect s_step_box[N_STEP];
static tui_rect s_step_down[N_STEP], s_step_value[N_STEP], s_step_up[N_STEP];
/* The bar itself, live cards only - set by draw_step_card and read by a tap.
   Empty while a card is disabled, so a tap cannot promise an unavailable
   adjustment. */
static tui_rect s_step_bar[N_STEP];
/* A finger dragging one of those bars (ls_slider_drag.h). */
static ls_slider_drag_t s_step_drag;
/* A tap on a +/- key lights it for a few frames, the same acknowledgement
   ls_quick's own panel gives: the value changing is the real answer, but it
   lands a frame or two later, and a key that looks the same before and after
   the touch is a key a thumb cannot tell it reached. */
#define STEP_FLASH_FRAMES 6
static int  s_step_flash = -1;      /* which of N_STEP, -1 none       */
static bool s_step_flash_up;        /* that one's '+' key, not '-'    */
static int  s_step_flash_ttl;
/* The VFO's frequency editor lives in the quick-control panel.  It is fixed
   storage: drawing and editing the keypad never allocate. */
static bool s_freq_keyboard;
static bool s_freq_invalid;
static char s_freq_entry[16];
static tui_rect s_freq_key[12], s_freq_action[3];

static void freq_entry_clear(void) { s_freq_entry[0] = '\0'; }
static void freq_entry_add(char c)
{
    ls_freq_entry_add(s_freq_entry, sizeof(s_freq_entry), c);
}

static void freq_entry_delete(void)
{
    ls_freq_entry_delete(s_freq_entry);
}

/* Parse MHz as integer Hz, with at most six fractional places. */
static bool freq_entry_hz(uint32_t *out)
{
    /* HF frequencies are typed in AM mode (SHORTWAVE puts it there); NFM
       and the decoders keep the tuner's 24 MHz floor. */
    return ls_freq_entry_hz_min(s_freq_entry, FM.mode == FM_MODE_AM ? LS_HF_MIN_HZ
                                                                     : LS_RTL_TUNER_MIN_HZ, out);
}

static void freq_entry_tune(void)
{
    uint32_t hz;
    if (!freq_entry_hz(&hz)) { s_freq_invalid = true; return; }
    scan_engine_stop();
    const bool was_locked = lakeshark_fm_frequency_locked();
    if (was_locked) lakeshark_fm_frequency_lock(false);
    ls_args_t args = {0}; ls_val_t out;
    args.n = 1; args.v[0].kind = LS_VAL_INT; args.v[0].i = (int32_t)hz;
    const bool ok = ls_action_call("fm.freq_hz", &args, &out,
                                   ls_quick_grant_builtin()) == LS_ACT_OK;
    if (ok) {
        lakeshark_fm_frequency_lock(true);
        s_freq_keyboard = false; s_freq_invalid = false;
    } else {
        if (was_locked) lakeshark_fm_frequency_lock(true);
        s_freq_invalid = true;
    }
}

static bool freq_key_char(char c)
{
    if ((c >= '0' && c <= '9') || c == '.') {
        freq_entry_add(c); s_freq_invalid = false; return true;
    }
    if (c == 'd' || c == 'D' || c == '<') {
        freq_entry_delete(); s_freq_invalid = false; return true;
    }
    if (c == 'c' || c == 'C') {
        freq_entry_clear(); s_freq_invalid = false; return true;
    }
    if (c == 't' || c == 'T') { freq_entry_tune(); return true; }
    if (c == 'x' || c == 'X') { s_freq_keyboard = false; return true; }
    return false;
}

static bool freq_keyboard_touch(int col, int row)
{
    const char c = ls_freq_pad_hit(s_freq_key, s_freq_action, col, row);
    if (c) return freq_key_char(c);
    return true;
}

static void band_picked(int index)
{
    /* The saved-channel scan owns the tuner too, and would leave the band again. */
    scan_engine_stop();
    ls_wf_preset_apply(LS_WF_SRC_FM, index);
}

static void open_band_picker(void)
{
    ls_picker_open("FM BAND", band_picked);
    const int n = ls_wf_preset_count(LS_WF_SRC_FM);
    for (int i = 0; i < n; ++i)
        ls_picker_add(ls_wf_preset_label(LS_WF_SRC_FM, i),
                      ls_wf_preset_detail(LS_WF_SRC_FM, i));
}

static void toggle_frequency_lock(void)
{
    if (FM.mode == FM_MODE_SCAN) ls_wf_fm_sweep(false);
    lakeshark_fm_frequency_lock(!lakeshark_fm_frequency_locked());
}

static void toggle_sweep(void)
{
    /* A span sweep and the saved-channel scan both own the tuner. Starting a
       sweep is an explicit radio change, so release the channel scanner here;
       merely opening the Spectrum view remains a view-only operation. */
    if (FM.mode != FM_MODE_SCAN) scan_engine_stop();
    ls_wf_fm_sweep(FM.mode != FM_MODE_SCAN);
    s_page = FM.mode == FM_MODE_SCAN ? 2 : 0;
}

/* ------------------------------------------------------------- OPTIONS -- */

/* What each mode has to set, and only that: squelch where the mode has one
   (FM gates on noise, AM on level), the
   paging rate and polarity for POCSAG, the channel for ACARS, and gain for
   whatever an SDR is doing. */

static void set_squelch(double value);

static double o_gain(const ls_opt_t *o) { (void)o; return FM.gain_tenths / 10.0; }
static void o_set_gain(const ls_opt_t *o, double db)
{
    (void)o;
    ls_args_t args = {.n = 1}; ls_val_t out;
    args.v[0].kind = LS_VAL_FLOAT; args.v[0].f = (float)db;
    ls_action_call("fm.gain", &args, &out, ls_quick_grant_builtin());
}
static void o_show_gain(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    ls_gain_text(fm_job(),out,n);
    if (n && out[0]>='0' && out[0]<='9') strncat(out," dB",n-strlen(out)-1);
}

static double o_squelch(const ls_opt_t *o) { (void)o; return lakeshark_fm_squelch_get(); }
static void o_set_squelch(const ls_opt_t *o, double v) { (void)o; set_squelch(v); }
static void o_show_squelch(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (hf_squelch_text(out, n)) return;
    if (FM.mode == FM_MODE_AM) snprintf(out, n, "%d.%d%%", lakeshark_fm_squelch_get() / 10, lakeshark_fm_squelch_get() % 10);
    else snprintf(out, n, "%d%%", lakeshark_fm_squelch_get());
}

/* The SDR's decoders run 512, 1200 and 2400 at once on AUTO; the chip hears
   one of 1200 and 2400 at a time. arg 1 is the chip's row. */
static const char *const BAUD_SDR[] = { "AUTO", "512", "1200", "2400" };
static const char *const BAUD_CHIP[] = { "AUTO", "1200", "2400" };
static const int BAUD_SDR_V[] = { 0, 512, 1200, 2400 };
static const int BAUD_CHIP_V[] = { 0, 1200, 2400 };

static int o_baud(const ls_opt_t *o)
{
    const int *v = o->arg ? BAUD_CHIP_V : BAUD_SDR_V;
    if (FM.pocsag_auto) return 0;
    for (int i = 1; i < o->n; i++) if (v[i] == FM.pocsag_baud) return i;
    return 1;
}
static void o_set_baud(const ls_opt_t *o, int i)
{
    const int *v = o->arg ? BAUD_CHIP_V : BAUD_SDR_V;
    if (i >= 0 && i < o->n) lakeshark_fm_set_baud(v[i]);
}
static void o_show_baud(const ls_opt_t *o, char *out, size_t n)
{
    if (!FM.pocsag_auto) { snprintf(out, n, "%d", FM.pocsag_baud); return; }
    /* On AUTO, the rate in use once there is one to name. The SX1262 pages
       through its FSK route (s_lora_pager); the LR2021 pages through its
       I/Q stream with the SDR decoder, which reports its lock like a dongle. */
    if (o->arg && s_lora_pager) snprintf(out, n, "AUTO (%d)", s_lora_baud ? s_lora_baud : 1200);
    else if (FM.pocsag_lock_baud) snprintf(out, n, "AUTO (%d)", FM.pocsag_lock_baud);
    else snprintf(out, n, "AUTO");
}

static const char *const POLARITY[] = { "AUTO", "NORMAL", "INVERTED" };
static int o_polarity(const ls_opt_t *o) { (void)o; return s_lora_pol; }
static void o_set_polarity(const ls_opt_t *o, int v)
{
    (void)o;
    s_lora_pol = v >= 0 && v < 3 ? v : 0;
    s_lora_flip_at = esp_timer_get_time() + LORA_FLIP_US;
}
static void o_show_polarity(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (s_lora_pol) snprintf(out, n, "%s", POLARITY[s_lora_pol]);
    else snprintf(out, n, "AUTO (%s)", s_lora_inv ? "inverted" : "normal");
}
/* Only the FSK route has a polarity to hold; the I/Q decoder takes either
   sense of the sync word by itself. */
static const char *o_polarity_why(const ls_opt_t *o)
{
    (void)o;
    return lora_iq() ? "the I/Q decoder takes both" : NULL;
}

static const char *const ACARS_CH[] = { "131.550", "130.025", "129.125", "136.975", "136.725", "136.775" };
static const uint32_t ACARS_HZ[] = { 131550000u, 130025000u, 129125000u, 136975000u, 136725000u, 136775000u };
#define ACARS_N ((int)(sizeof(ACARS_HZ) / sizeof(ACARS_HZ[0])))
static int o_acars(const ls_opt_t *o)
{
    (void)o;
    for (int i = 0; i < ACARS_N; i++) if (FM.freq_hz == ACARS_HZ[i]) return i;
    return -1;
}
static void o_set_acars(const ls_opt_t *o, int i)
{
    (void)o;
    if (i < 0 || i >= ACARS_N) return;
    ls_args_t args = {.n = 1}; ls_val_t out;
    args.v[0].kind = LS_VAL_INT; args.v[0].i = (int32_t)ACARS_HZ[i];
    /* The keypad's order: release, tune, hold the new carrier. */
    lakeshark_fm_frequency_lock(false);
    if (ls_action_call("fm.freq_hz", &args, &out, ls_quick_grant_builtin()) == LS_ACT_OK)
        lakeshark_fm_frequency_lock(true);
}
static void o_show_acars(const ls_opt_t *o, char *out, size_t n)
{
    const int i = o_acars(o);
    if (i >= 0) snprintf(out, n, "%s MHz", ACARS_CH[i]);
    else snprintf(out, n, "%.3f MHz", FM.freq_hz / 1e6);
}

#define OPT_GAIN { .label = "GAIN", .kind = LS_OPT_LEVEL, .step = 2, .radios = LS_OPT_SDR, \
                   .num = o_gain, .set_num = o_set_gain, .lo = 0, .hi = 49.6, \
                   .unit = "dB, 0 is automatic", .show = o_show_gain }

static int o_tone(const ls_opt_t *o) { (void)o; return FM.tone_required; }
static void o_set_tone(const ls_opt_t *o, int v)
{
    (void)o;
    if (v < 0 || v >= FM_TONE_CHOICES) return;
    FM.tone_required = (uint16_t)v;
    /* Saved NFM memories retain the receive gate; free VFOs stay transient. */
    int zone = scan_engine_get_zone();
    for (int i = 0; i < scan_channels_count(); ++i) {
        const scan_channel_t *c = scan_channel_get(i);
        if (c && c->mode == SCAN_MODE_NFM && c->freq_hz == FM.freq_hz &&
            (zone < 0 || c->zone == zone)) {
            scan_channel_set_tone(i, (uint16_t)v);
            break;
        }
    }
}
static void o_show_tone(const ls_opt_t *o, char *out, size_t n)
{
    (void)o; fm_tone_label(FM.tone_required, out, n);
}
static int o_tone_show(const ls_opt_t *o) { (void)o; return FM.tone_show; }
static void o_set_tone_show(const ls_opt_t *o, int v) { (void)o; FM.tone_show = v != 0; }
/* SAVE TO FREQS: the carrier and the mode as they are, into mine.csv. FREQS
   says how it went in a banner, so this list needs no line of its own. */
static const char *freqs_mode(void)
{
    switch (FM.mode) {
    case FM_MODE_WFM:    return "WFM";
    case FM_MODE_AM:     return fm_hf_demod_label(fm_hf_get()->demod);   /* AM SAM USB LSB CW DSB */
    case FM_MODE_POCSAG: return "POCSAG";
    case FM_MODE_ACARS:  return "ACARS";
    case FM_MODE_APRS:   return "APRS";
    case FM_MODE_AIS:    return "AIS";
    default:             return "NFM";
    }
}
static void o_freqs_save(const ls_opt_t *o)
{
    (void)o;
    char said[96];
    ls_freqs_offer(FM.freq_hz, freqs_mode(), NULL, "fm", said, sizeof(said));
}
static void o_freqs_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%.4f", FM.freq_hz / 1e6);
}
#define OPT_FREQS_SAVE { .label = "SAVE TO FREQS", .kind = LS_OPT_ACTION, .act = o_freqs_save, .show = o_freqs_show }
static const ls_opt_t OPT_TONE[] = {
    { .label = "TONE SQUELCH", .kind = LS_OPT_CYCLE, .n = FM_TONE_CHOICES,
      .get = o_tone, .set = o_set_tone, .show = o_show_tone, .step = 1 },
    { .label = "DETECTED", .kind = LS_OPT_TOGGLE,
      .get = o_tone_show, .set = o_set_tone_show },
};
static const ls_opt_ctx_t CTX_TONE = {
    .name = "TONE", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TONE)
};
/* NFM's filter, the same one the strip's FILTER keys move (fm_rx: 12.5 kHz
   first), so it is remembered and the screen and this row agree. */
static const char *const LR_CHANNELS[] = { "12.5 kHz", "25 kHz" };
static int o_lr_channel(const ls_opt_t *o) { (void)o; return fm_rx_filter_index(FM_RX_NFM); }
static void o_set_lr_channel(const ls_opt_t *o, int value) { (void)o; fm_rx_set_filter_index(FM_RX_NFM, value); }
/* SSTV listens on NFM, AM and the HF chain's USB/LSB alike. */
#define OPT_SSTV { .label = "SSTV PICTURES", .kind = LS_OPT_TOGGLE, .get = fm_sstv_opt_get, \
                   .set = fm_sstv_opt_set }
static void o_iq_health(const ls_opt_t *o, char *out, size_t n)
{
    if (o->arg==3) {
        snprintf(out,n,"%lu kB/s",(unsigned long)FM.iq_bytes_sec/1000);
        return;
    }
    unsigned long v=o->arg==0 ? (unsigned long)FM.lr_lost_pairs :
                    o->arg==1 ? (unsigned long)FM.lr_gaps : (unsigned long)FM.lr_audio_drops;
    snprintf(out,n,"%lu",v);
}
static const ls_opt_t OPT_IQ_HEALTH[] = {
    { .label="IQ RATE", .kind=LS_OPT_ACTION, .show=o_iq_health, .arg=3 },
    { .label="LOST PAIRS", .kind=LS_OPT_ACTION, .show=o_iq_health },
    { .label="GAPS", .kind=LS_OPT_ACTION, .show=o_iq_health, .arg=1 },
    { .label="AUDIO DROPS", .kind=LS_OPT_ACTION, .show=o_iq_health, .arg=2 },
};
static const ls_opt_ctx_t CTX_IQ_HEALTH = {
    .name="LR IQ", .job=LS_RSEL_FM, .radio=LS_RSEL_LORA, LS_OPT_ROWS(OPT_IQ_HEALTH)
};
#define OPT_IQ_STATUS { .label="LR IQ STATUS", .kind=LS_OPT_MENU, .radios=LS_OPT_LORA, .sub=&CTX_IQ_HEALTH }
static const ls_opt_t OPT_NFM[] = {
    { .label = "CHANNEL", .kind = LS_OPT_CYCLE, .radios = LS_OPT_LORA,
      .names = LR_CHANNELS, .n = 2, .get = o_lr_channel, .set = o_set_lr_channel },
    { .label = "TONE", .kind = LS_OPT_MENU, .sub = &CTX_TONE, .show = o_show_tone },
    OPT_IQ_STATUS,
    LS_CALLS_MENU,
    { .label = "SQUELCH", .kind = LS_OPT_LEVEL, .step = 1, .show = o_show_squelch, .num = o_squelch, .set_num = o_set_squelch,
      .lo = 0, .hi = 100, .unit = "0 opens on anything, 100 on nothing" },
    OPT_GAIN,
    LS_RFFE_MENUS,
    OPT_SSTV,
    OPT_FREQS_SAVE,
};
/* HF rows. They sit on AM's list because HF is AM mode on the HF chain;
   while the chain is off (plain AM on airband) they say why not. */
static const char *hf_only(const ls_opt_t *o)
{
    (void)o;
    return hf_on() ? NULL : "below 30 MHz, or SSB/CW";
}
/* FILTER: the demod's own list of widths, narrowest first. */
static void open_filter_picker(void);
static void o_hf_filter(const ls_opt_t *o) { (void)o; open_filter_picker(); }
static void o_show_hf_filter(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    const uint32_t w = fm_hf_filter_hz(fm_hf_get());
    if (w < 1000) snprintf(out, n, "%u Hz", (unsigned)w);
    else snprintf(out, n, "%u.%u kHz", (unsigned)(w / 1000), (unsigned)(w % 1000 / 100));
}
static const char *const CW_SIDES[] = { "UPPER", "LOWER" };
static int o_cw_side(const ls_opt_t *o) { (void)o; return fm_hf_get()->cw_lower ? 1 : 0; }
static void o_set_cw_side(const ls_opt_t *o, int v) { (void)o; fm_hf_set_cw_lower(v != 0); }
static const char *const HF_AGCS[] = { "FAST", "SLOW", "OFF" };
static int o_hf_agc(const ls_opt_t *o) { (void)o; return fm_hf_get()->agc; }
static void o_set_hf_agc(const ls_opt_t *o, int v) { (void)o; fm_hf_set_agc(v); }
static const char *const HF_NBS[] = { "OFF", "LOW", "HIGH" };
static int o_hf_nb(const ls_opt_t *o) { (void)o; return fm_hf_get()->nb; }
static void o_set_hf_nb(const ls_opt_t *o, int v) { (void)o; fm_hf_set_nb(v); }
static double o_hf_rit(const ls_opt_t *o) { (void)o; return fm_hf_get()->rit_hz; }
static void o_set_hf_rit(const ls_opt_t *o, double v) { (void)o; fm_hf_set_rit((int)(v >= 0 ? v + 0.5 : v - 0.5)); }
static void o_show_hf_rit(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%+d Hz", fm_hf_get()->rit_hz);
}
static double o_hf_pitch(const ls_opt_t *o) { (void)o; return fm_hf_get()->pitch_hz; }
static void o_set_hf_pitch(const ls_opt_t *o, double v) { (void)o; fm_hf_set_pitch((int)(v + 0.5)); }
static const char *cw_only(const ls_opt_t *o)
{
    (void)o;
    return fm_hf_get()->demod == FM_HF_CW ? NULL : "CW only";
}
static void o_hf_bands(const ls_opt_t *o) { (void)o; open_hf_band_picker(); }
static void o_show_hf_band(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%s", hf_on() ? hf_band_word() : "--");
}
static const ls_opt_t OPT_HF_MORE[] = {
    { .label = "AGC", .kind = LS_OPT_CYCLE, .names = HF_AGCS, .n = 3,
      .get = o_hf_agc, .set = o_set_hf_agc, .why_not = hf_only, .step = 1 },
    { .label = "BLANKER", .kind = LS_OPT_CYCLE, .names = HF_NBS, .n = 3,
      .get = o_hf_nb, .set = o_set_hf_nb, .why_not = hf_only, .step = 1 },
    { .label = "CW PITCH", .kind = LS_OPT_LEVEL, .step = 10, .num = o_hf_pitch,
      .set_num = o_set_hf_pitch, .lo = FM_HF_PITCH_MIN_HZ, .hi = FM_HF_PITCH_MAX_HZ,
      .unit = "Hz the CW carrier is heard at", .why_not = cw_only },
    { .label = "CW SIDE", .kind = LS_OPT_CYCLE, .names = CW_SIDES, .n = 2,
      .get = o_cw_side, .set = o_set_cw_side, .why_not = cw_only, .step = 1 },
};
/* What the receiver page has a bar or a key for, while it shows it. */
static bool fm_on_page(const ls_opt_t *o);
static const ls_opt_ctx_t CTX_HF_MORE = {
    .name = "HF SOUND", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_HF_MORE)
};
/* The airband / CB channel scanner: on both AM lists, since CB on 27 MHz
   is on the HF chain until a scan starts and the scanner takes the LO. */
#define OPT_AIR_SCAN { .label = "CHANNEL SCAN", .kind = LS_OPT_MENU, .radios = LS_OPT_SDR, \
                       .sub = &fm_air_options, .show = fm_air_options_show }
/* Plain AM (airband) keeps its list. */
static const ls_opt_t OPT_AM[] = {
    OPT_IQ_STATUS,
    LS_CALLS_MENU,
    { .label = "SQUELCH", .kind = LS_OPT_LEVEL, .step = 1, .show = o_show_squelch, .num = o_squelch, .set_num = o_set_squelch,
      .lo = 0, .hi = 100, .unit = "carrier level, tenths of a percent" },
    OPT_GAIN,
    LS_RFFE_MENUS,
    OPT_AIR_SCAN,
    OPT_SSTV,
    OPT_FREQS_SAVE,
};
/* HF: what is changed while tuning first, the rest a level down. */
static const ls_opt_t OPT_HF[] = {
    OPT_IQ_STATUS,
    { .label = "FILTER", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .act = o_hf_filter,
      .show = o_show_hf_filter, .why_not = hf_only },
    { .label = "CLARIFIER", .kind = LS_OPT_LEVEL, .step = FM_HF_RIT_STEP_HZ,
      .num = o_hf_rit, .set_num = o_set_hf_rit, .show = o_show_hf_rit,
      .lo = -FM_HF_RIT_MAX_HZ, .hi = FM_HF_RIT_MAX_HZ,
      .unit = "Hz, moves what is heard, not the dial", .why_not = hf_only },
    { .label = "BAND", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .act = o_hf_bands, .show = o_show_hf_band },
    { .label = "SQUELCH", .kind = LS_OPT_LEVEL, .step = 1, .show = o_show_squelch, .num = o_squelch, .set_num = o_set_squelch,
      .lo = 0, .hi = 100, .unit = "0 open; 1-100 is -110 to -20 dBFS" },
    OPT_GAIN,
    { .label = "HF SOUND", .kind = LS_OPT_MENU, .sub = &CTX_HF_MORE },
    LS_CALLS_MENU,
    LS_RFFE_MENUS,
    OPT_AIR_SCAN,
    OPT_SSTV,
    OPT_FREQS_SAVE,
};
static const ls_opt_t OPT_GAIN_ONLY[] = { OPT_GAIN, LS_RFFE_MENUS };
static int o_pager_voice(const ls_opt_t *o) { (void)o; return FM.pager_voice; }
static void o_set_pager_voice(const ls_opt_t *o, int v) { (void)o; lakeshark_fm_pager_voice(v != 0); }
static const ls_opt_t OPT_POCSAG[] = {
    { .label = "BAUD", .kind = LS_OPT_CYCLE, .radios = LS_OPT_SDR, .arg = 0,
      .names = BAUD_SDR, .n = 4, .get = o_baud, .set = o_set_baud, .show = o_show_baud },
    { .label = "BAUD", .kind = LS_OPT_CYCLE, .radios = LS_OPT_LORA, .arg = 1,
      .names = BAUD_CHIP, .n = 3, .get = o_baud, .set = o_set_baud, .show = o_show_baud },
    { .label = "POLARITY", .kind = LS_OPT_CYCLE, .radios = LS_OPT_LORA,
      .names = POLARITY, .n = 3, .get = o_polarity, .set = o_set_polarity, .show = o_show_polarity,
      .why_not = o_polarity_why },
    /* The RX HEAD runs the voice beside the decoder: hear the channel too. */
    { .label = "HEAR CHANNEL", .kind = LS_OPT_TOGGLE, .radios = LS_OPT_SDR | LS_OPT_LORA,
      .get = o_pager_voice, .set = o_set_pager_voice },
    OPT_GAIN,
    LS_RFFE_MENUS,
    OPT_FREQS_SAVE,
};
static const ls_opt_t OPT_ACARS[] = {
    { .label = "CHANNEL", .kind = LS_OPT_CYCLE, .names = ACARS_CH, .n = 6,
      .get = o_acars, .set = o_set_acars, .show = o_show_acars },
    OPT_GAIN,
    LS_RFFE_MENUS,
    OPT_FREQS_SAVE,
};

static const ls_opt_ctx_t CTX_NFM    = { .name = "NFM", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_NFM) };
static const ls_opt_ctx_t CTX_AM     = { .name = "AM", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_AM) };
static const ls_opt_ctx_t CTX_HF     = { .name = "AM/SSB", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_HF) };
static const ls_opt_ctx_t CTX_POCSAG = { .name = "POCSAG", .job = LS_RSEL_PAGER, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_POCSAG) };
static const ls_opt_ctx_t CTX_FLEX   = { .name = "FLEX", .job = LS_RSEL_PAGER, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_GAIN_ONLY) };
static const ls_opt_ctx_t CTX_ACARS  = { .name = "ACARS", .job = LS_RSEL_ACARS, .radio = LS_RSEL_NONE, .page_has = fm_on_page, LS_OPT_ROWS(OPT_ACARS) };

/* The mode's, or NULL in a sweep, which has nothing here to set. */
static const ls_opt_ctx_t *fm_options(void)
{
    switch (FM.mode) {
    case FM_MODE_LISTEN: return &CTX_NFM;
    case FM_MODE_WFM:    return fm_wfm_settings();
    case FM_MODE_AM:     return hf_on() ? &CTX_HF : &CTX_AM;
    case FM_MODE_POCSAG: return &CTX_POCSAG;
    case FM_MODE_FLEX:   return &CTX_FLEX;
    case FM_MODE_ACARS:  return &CTX_ACARS;
    case FM_MODE_SAME:   return fm_same_settings();
    case FM_MODE_APRS:   return fm_aprs_settings();
    case FM_MODE_AIS:    return fm_ais_settings();
    default:             return NULL;
    }
}

/* MODE, BAND, TUNE and LOCK, then the four every app carries.

   On the VFO page VOLUME and SQUELCH were buttons here as well as steppers
   below and readouts in the panel: three places for one number. There they
   are steppers only, with the value inside, and TUNE takes the slot as a
   button the size of its neighbours instead of a slab across the pane. The
   other pages have no steppers, so they keep VOLUME and SQUELCH here. */
static int ctl_count(bool vfo)
{
    const int opts = ls_opt_count(fm_options()) ? 1 : 0;
    /* The keyboard/keypad toggle moved to its own button beside the view
       tabs (see draw_kbd_toggle); it no longer takes a slot here. */
    return (vfo ? 7 + opts : 9 + opts) + (vfo && ls_tui_is_square() ? 3 : 0);
}

static int draw_controls(tui_surface *sf, tui_rect area, bool vfo)
{
    char locked[20];
    const uint32_t lock_hz = lakeshark_fm_frequency_lock_hz();
    if (lock_hz) snprintf(locked, sizeof(locked), "%.4f", lock_hz / 1e6);
    else snprintf(locked, sizeof(locked), "OFF");
    char band[16], vol[12], sql[16];
    snprintf(vol, sizeof(vol), "%d%%", audio_volume_get());
    squelch_text(sql, sizeof(sql));
    const bool wide = ls_tui_is_wide();
    /* APRS sits on one channel, so name it; the sweep presets are for the rest. */
    if (FM.mode == FM_MODE_APRS) snprintf(band, sizeof(band), "%.2f", aprs_frequency() / 1e6);
    else snprintf(band, sizeof(band), "%s", FM.mode == FM_MODE_AIS ? "87B/88B"
                  : hf_on() ? hf_band_word() : ls_wf_preset_current(LS_WF_SRC_FM));
    const bool opts = ls_opt_count(fm_options()) > 0;
    ls_btn_t buttons[CTL__COUNT];
    s_ctl_n = 0;
#define CTL(id, ...) do { buttons[s_ctl_n] = (ls_btn_t)__VA_ARGS__; \
                          s_ctl_id[s_ctl_n++] = (uint8_t)(id); } while (0)
    CTL(CTL_MODE, {"MODE", mode_word(), 'e', false, false, false});
    CTL(CTL_BAND, {"BAND", band, 'n', false, false, false});
    if (!vfo) {
        CTL(CTL_VOLUME, {wide ? "VOL" : "VOLUME", vol, 'v', false, false, false});
        CTL(CTL_SQUELCH, {wide ? "SQL" : "SQUELCH", sql, 'q',
                          carrier_state(sig_kind()).open, false, false});
    }
    CTL(CTL_LOCK, {"LOCK", locked, 'k', lakeshark_fm_frequency_locked(), false, false});
    buttons[s_ctl_n] = ls_rsel_button(fm_job()); s_ctl_id[s_ctl_n++] = CTL_RADIO;
    if (opts) {
        buttons[s_ctl_n] = ls_opt_button(fm_options());
        /* Landscape's ten-key row: MODE already names the mode. */
        if (wide && !vfo) buttons[s_ctl_n].value = NULL;
        s_ctl_id[s_ctl_n++] = CTL_OPTIONS;
    }
    CTL(CTL_CALLS, {"CALLS", NULL, '5', false, false, false});
    CTL(CTL_HERE, {"HERE", ls_here_count(&HERE), '7', false, false, false});
    CTL(CTL_MUTE, {"MUTE", audio_is_muted() ? "ON" : "OFF", 'b', audio_is_muted(), false, false});
    if (vfo && ls_tui_is_square()) {
        CTL(CTL_MEMORY, {"MEMORY", NULL, 'y', s_mem_open, false, false});
        CTL(CTL_NARROW, {"SPAN -", NULL, 'z', false, !fm_band_span_can(-1), false});
        CTL(CTL_WIDEN, {"SPAN +", NULL, 'Z', false, !fm_band_span_can(1), false});
    }
#undef CTL
    s_controls = area;
    if ((area.h>=4 || !area.h) && !ls_tui_compact() && !ls_tui_is_square() && !ls_tui_keyboard_mode()) {
        int rows=wide ? 1 : 2;
        /* The full frequency is in the signal card. Keep the BAND key
           readable when the preset includes a second copy of it. */
        if (strlen(band)>8) {
            char *space=strchr(band,' ');
            if (space && space-band<=8) *space=0;
        }
        if (strlen(locked)>8) snprintf(locked,sizeof(locked),"ON");
        if (area.h) ls_btn_bar_radio(sf, area, buttons, s_ctl_n, -1, LS_BTN_SLOT_SCREEN,
                                     LS_BTN_RADIO_RAISED, rows, NULL);
        else ls_btn_bar_radio(sf, s_controls, buttons, s_ctl_n, -1, LS_BTN_SLOT_SCREEN,
                              LS_BTN_RADIO_RAISED, 0, NULL);
    } else ls_btn_bar_radio(sf, s_controls, buttons, s_ctl_n, -1, LS_BTN_SLOT_SCREEN,
                            LS_BTN_RADIO_RAISED, 0, NULL);
    return area.h;
}

static void set_squelch(double value);

static void set_volume(double value)
{
    if (!(value >= 0 && value <= 100)) return;
    ls_args_t args = {.n = 1}; ls_val_t out;
    args.v[0].kind = LS_VAL_INT; args.v[0].i = (int)(value + 0.5);
    ls_action_call("audio.volume", &args, &out, ls_quick_grant_builtin());
}

static void panel_set_volume_pct(int pct)
{
    set_volume((double)pct);
}

static void panel_set_squelch_pct(int pct)
{
    set_squelch((double)pct);
}

/* The scanner deck's volume under a dragging finger: heard, not saved. */
static void panel_preview_volume_pct(int pct)
{
    audio_volume_preview(pct);
}

static void set_gain(double db)
{
    if (!(db >= 0 && db <= 49.6)) return;
    o_set_gain(NULL, db);
}

static void open_volume_entry(void)
{
    ls_numpad_open("VOLUME", "0 to 100", audio_volume_get(), set_volume);
}

static void open_squelch_entry(void)
{
    ls_numpad_open("SQUELCH", squelch_hint(), lakeshark_fm_squelch_get(), set_squelch);
}

static void open_gain_entry(void)
{
    ls_numpad_open("GAIN", "dB, 0 is automatic", FM.gain_tenths / 10.0, set_gain);
}

/* Shared by the relocated keyboard/keypad button and nothing else now -
   draw_controls() no longer carries a CTL_TUNE slot. */
static void toggle_freq_keyboard(void)
{
    if (s_mem_open && !s_freq_keyboard) { s_mem_open = false; if (!ls_tui_is_square()) return; }
    if (s_freq_keyboard) s_freq_keyboard = false;
    else { scan_engine_stop(); freq_entry_clear(); s_freq_invalid = false; s_freq_keyboard = true; }
}

static bool control_action(int slot)
{
    if (slot < 0 || slot >= s_ctl_n) return false;
    switch (s_ctl_id[slot]) {
    case CTL_MODE:    open_mode_picker(); return true;
    case CTL_BAND:    if (hf_on()) open_hf_band_picker(); else open_band_picker(); return true;
    case CTL_VOLUME:  open_volume_entry(); return true;
    case CTL_SQUELCH: open_squelch_entry(); return true;
    case CTL_LOCK:    toggle_frequency_lock(); return true;
    case CTL_RADIO:   open_radio(); return true;
    case CTL_OPTIONS: ls_opt_open(fm_options()); return true;
    case CTL_CALLS:   ls_calls_open("FM"); ls_wf_source_release(); return true;
    case CTL_MUTE:    audio_toggle_mute(); return true;
    case CTL_HERE:    here_open(); return true;
    case CTL_MEMORY:  mem_toggle(); return true;
    case CTL_NARROW:  fm_band_span_step(-1); return true;
    case CTL_WIDEN:   fm_band_span_step(1); return true;
    default:          return false;
    }
}

/* ------------------------------------------------------------ steppers -- */

/* Legacy numeric entry takes SDR dB. The tray also handles LR steps. */
static bool fm_sdr_gain(void)
{
    return !FM.lr_iq_active && ls_rsel_effective(fm_job()) != LS_RSEL_LORA;
}

static void fm_step_gain(int delta)
{
    ls_gain_t g = {0};
    if (!ls_gain_read(&g,fm_job())) return;
    int step = !delta ? -1 : g.setting ? g.index + delta : delta > 0 ? 0 : g.count-1;
    if (step < g.count) ls_gain_set(&g,step,true);
}

static void fm_gain_bar(double db, bool save)
{
    ls_gain_t g = {0};
    if (!ls_gain_read(&g,fm_job())) return;
    ls_gain_set(&g,(int)(db*(g.count-1)/49.6+0.5),save);
}

static float step_value(int i, char *out, size_t n)
{
    switch (i) {
    case 0: snprintf(out, n, "%d%%", audio_volume_get()); break;
    case 1:
        {
            static ls_gain_t g;
            if (!ls_gain_read(&g,fm_job()) || !g.live) {
                snprintf(out,n,"--");
                return 0;
            }
            if (g.radio == LS_RSEL_LORA)
                snprintf(out,n,"%s %d",g.automatic ? "AUTO" : g.read_step ? "STEP" : "SET",g.applied);
            else if (g.automatic) snprintf(out,n,"AUTO");
            else snprintf(out,n,"%d.%d",g.applied / 10,g.applied % 10);
            return g.automatic ? 0 : (float)g.index/(g.count-1);
        }
    default:
        if (!mode_has_squelch()) { snprintf(out, n, "NONE"); break; }
        const int sql = lakeshark_fm_squelch_get();
        const char *state = FM.squelch_open ? "OPEN" : "SHUT";
        if (hf_on() && sql > 0)
            snprintf(out, n, "%.0fdB %s", (double)fm_hf_squelch_dbfs(sql), state);
        else
            snprintf(out, n, "%d%% %s", sql, state);
        break;
    }
    return (i == 0 ? audio_volume_get() : lakeshark_fm_squelch_get()) / 100.0f;
}

/* ========================================================== THE GLASS == */

/* A HANDHELD'S LCD, NOT ANOTHER APP CARD.

   The VFO page is one piece of glass with a control deck under it, the way
   the radio it is pretending to be is laid out. Everything on the glass is
   text cells: the carrier is drawn in block figures four cells wide and five
   tall - about twenty times the area of a line of type, which is what makes
   it readable at arm's length - over the faint "every segment" ghost a real
   LCD shows. Thin underscore-and-pipe segments were tried first and were
   unreadable on the panel; strokes a whole cell thick are not.

   The only state the glass keeps is the trace ring below. It samples the
   signal the squelch is already measuring, one value a frame, so the moving
   history costs no acquisition, no FFT and no buffer beyond these bytes. */

/* The rail of annunciators: what the receiver is, and the three states a
   thumb can put it into without looking. */
static void lcd_rail(tui_surface *sf, tui_rect r, int x0, int y, int iw)
{
    const ls_btn_t radio = ls_rsel_button(fm_job());
    const bool tone = FM.mode == FM_MODE_LISTEN && FM.tone_show &&
                      FM.tone_detected.selection != 0;
    const ls_radio_chip_t left[] = {
        { mode_word(), true, rx_now() >= 0 ? RX_HUE[rx_now()] : TUI_YELLOW },
        { radio.value, true, TUI_BLUE }
    };
    const ls_radio_chip_t right[] = {
        { "LOCK", lakeshark_fm_frequency_locked(), TUI_GREEN },
        { "MUTE", audio_is_muted(), TUI_RED },
        { "TONE", tone, TUI_MAGENTA }
    };
    /* WFM has no tone gate: its lamps are the pilot and the RDS lock. */
    const ls_radio_chip_t wfm[] = {
        { "LOCK", lakeshark_fm_frequency_locked(), TUI_GREEN },
        { "MUTE", audio_is_muted(), TUI_RED },
        { "STEREO", fm_rds_stereo(), TUI_GREEN },
        { "RDS", fm_rds_synced(), TUI_CYAN }
    };
    if (ls_tui_is_square()) ls_sq_rail(sf, r, x0 - 1, y, iw + 2, left, 2, FM.mode == FM_MODE_WFM ? wfm : right, FM.mode == FM_MODE_WFM ? 4 : 3);
    else if (FM.mode == FM_MODE_WFM) ls_radio_glass_rail(sf, r, x0, y, iw, left, 2, wfm, 4);
    else ls_radio_glass_rail(sf, r, x0, y, iw, left, 2, right, 3);
}

/* THE HF LINE: band, demod and filter, AGC, blanker, clarifier, in the
   colours they are on the scope below. The band is coloured for what lives
   there - broadcasting, amateurs, CB, the time stations. */
static int draw_hf_line(tui_surface *sf, tui_rect r, int x, int y, int w)
{
    static const uint8_t KIND[] = { TUI_YELLOW, TUI_GREEN, TUI_MAGENTA, TUI_CYAN };
    const fm_hf_settings_t *h = fm_hf_get();
    const int end = x + w;
    char buf[24];
    const int b = fm_hf_band_find(FM.freq_hz);
    if (b >= 0) {
        const fm_hf_band_t *band = fm_hf_band(b);
        const uint8_t hue = band->kind < 4 ? KIND[band->kind] : TUI_WHITE;
        tui_put_str(sf, r, x, y, band->name, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        x += (int)strlen(band->name) + 2;
    }
    o_show_hf_filter(NULL, buf, sizeof(buf));
    char dm[32];
    snprintf(dm, sizeof(dm), "%s %s", fm_hf_demod_label(h->demod), buf);
    if (x + (int)strlen(dm) <= end) {
        tui_put_str(sf, r, x, y, dm, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        x += (int)strlen(dm) + 2;
    }
    if (x + 8 <= end) x = kv(sf, r, x, y, "AGC", fm_hf_agc_label(h->agc),
                             TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    if (x + 7 <= end && h->nb)
        x = kv(sf, r, x, y, "NB", fm_hf_nb_label(h->nb), TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    if (x + 9 <= end && h->rit_hz) {
        snprintf(buf, sizeof(buf), "%+d", h->rit_hz);
        x = kv(sf, r, x, y, "RIT", buf, TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK));
    }
    return x;
}

/* THE PASSBAND SCOPE, where NFM keeps its activity trace.

   +-12 kHz of the real spectrum around the dial in braille columns (the FFT
   the waterfall already runs, 1 kHz a bin, so it moves only when the band
   does), over the filter drawn as a skirt: '_' outside, '/' '\' at the edges
   and '=' across what is heard, with the carrier '|' and, when the clarifier
   is off centre, a '^' where the passband has moved to. The demod and width
   sit inside the passband they name. */
/* PSRAM: internal RAM is the DMA pool. */
EXT_RAM_BSS_ATTR static float s_hf_bins[FM_SPECTRUM_BINS];
EXT_RAM_BSS_ATTR static float s_hf_cols[2 * 96];
static int hf_scope_half(void)
{
    const uint8_t d = fm_hf_get()->demod;
    return d == FM_HF_CW ? 3000 : d == FM_HF_USB || d == FM_HF_LSB ? 6000 : 12000;
}

static void draw_hf_scope(tui_surface *sf, tui_rect r, int x0, int y0, int w, int h)
{
    if (w < 16 || h < 2) return;
    const fm_hf_settings_t *st = fm_hf_get();
    /* Wide enough to see the neighbours, narrow enough that the passband
       is more than a few columns: +-12 kHz for AM, 6 for SSB, 3 for CW. */
    const int half = hf_scope_half() / s_hf_div;
    const int base = y0 + h - 1;          /* the skirt row */
    const int rows = h - 1;               /* braille rows above it */
    int32_t lo, hi;
    hf_demod_passband((hf_demod_mode_t)st->demod, fm_hf_filter_hz(st), &lo, &hi);
    lo += st->rit_hz;
    hi += st->rit_hz;
    const double hz_per_col = 2.0 * half / (double)w;

    /* The spectrum, from the shared FFT; flat and still when it is not running. */
    fm_spectrum_enable(true);
    fm_spectrum_snapshot_t snap;
    const bool live = fm_spectrum_read(s_hf_bins, FM_SPECTRUM_BINS,
                                       (uint32_t)(esp_timer_get_time() / 1000), &snap) &&
                      snap.span_hz > 0;
    if (live && rows > 0) {
        /* Scale to what is on screen: the quietest column is the floor. */
        float lo_v = 1.0f, hi_v = 0.0f;
        float *col = s_hf_cols;
        const int cap = (int)(sizeof(s_hf_cols) / sizeof(s_hf_cols[0]));
        const int n = 2 * w < cap ? 2 * w : cap;
        for (int c = 0; c < n; ++c) {
            const double off = s_hf_view.offset - half + (c + 0.5) * half * 2.0 / n;
            const double f = (double)FM.freq_hz + off - (double)snap.center_hz;
            const double bin = f / ((double)snap.span_hz / FM_SPECTRUM_BINS) + FM_SPECTRUM_BINS / 2;
            if (bin < 0 || bin >= FM_SPECTRUM_BINS - 1) { col[c] = -1; continue; }
            int b0 = (int)bin;
            const float t = (float)(bin - b0);
            if (b0 < 0) b0 = 0;
            if (b0 > FM_SPECTRUM_BINS - 2) b0 = FM_SPECTRUM_BINS - 2;
            const float v = s_hf_bins[b0] * (1.0f - t) + s_hf_bins[b0 + 1] * t;
            col[c] = v;
            if (v < lo_v) lo_v = v;
            if (v > hi_v) hi_v = v;
        }
        if (hi_v < lo_v + 0.15f) hi_v = lo_v + 0.15f;
        const int dots = rows * 4;
        for (int x = 0; x < w && 2 * x + 1 < n; ++x) {
            const double off = s_hf_view.offset - half + (x + 0.5) * hz_per_col;
            const bool in = off >= lo && off <= hi;
            const uint8_t ink = TUI_ATTR(in ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN, TUI_BLACK);
            int lv[2];
            for (int k = 0; k < 2; ++k) {
                lv[k] = (int)((col[2 * x + k] - lo_v) / (hi_v - lo_v) * (float)dots + 0.5f);
                if (lv[k] < 1) lv[k] = col[2*x+k] < 0 ? 0 : 1;   /* the floor is a line of dots */
            }
            for (int row = 0; row < rows; ++row) {
                const int below = (rows - 1 - row) * 4;
                int bits = 0;
                for (int k = 0; k < 2; ++k) {
                    int hgt = lv[k] - below;
                    if (hgt > 4) hgt = 4;
                    if (hgt > 0) bits |= ls_braille_column((unsigned)hgt, k);
                }
                if (bits) ls_braille_put(sf, r, x0 + x, y0 + row, (int16_t)(0x2800 | bits), ink);
            }
        }
    } else if (rows > 0) {
        tui_put_str(sf, r, x0, y0 + rows - 1, ls_tr("no spectrum yet"), LS_ATTR_DIM);
    }

    /* The skirt, the carrier and the clarifier. */
    int run0 = -1, run1 = -1;
    for (int x = 0; x < w; ++x) {
        const double a = s_hf_view.offset - half + x * hz_per_col, b = a + hz_per_col;
        char g = '_';
        uint8_t c = TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK);
        if (b > lo && a < hi) {
            const bool left = a <= lo, right = b >= hi;
            g = left ? '/' : right ? '\\' : '=';
            c = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
            if (!left && !right) { if (run0 < 0) run0 = x; run1 = x; }
        }
        if (a <= 0.0 && b > 0.0) { g = '|'; c = TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK); }
        else if (st->rit_hz && a <= st->rit_hz && b > st->rit_hz) {
            g = '^'; c = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
        }
        tui_put_char(sf, r, x0 + x, base, g, c);
    }
    /* The demod inside its own passband when it fits, else under the scale. */
    char name[16];
    snprintf(name, sizeof(name), "%s", fm_hf_demod_label(st->demod));
    const int nl = (int)strlen(name);
    const int dial_x = (int)((half - s_hf_view.offset) / hz_per_col);
    if (run0 >= 0 && run1 - run0 + 1 >= nl + 2) {
        int nx = run0 + (run1 - run0 + 1 - nl) / 2;
        if (nx <= dial_x && nx + nl > dial_x) nx = dial_x + 1 <= run1 - nl ? dial_x + 1 : nx;
        tui_put_str(sf, r, x0 + nx, base, name, TUI_ATTR(TUI_BLACK, TUI_YELLOW));
    }
    if (w >= 30) {
        char edge[16];
        snprintf(edge, sizeof(edge), "%+dk", (s_hf_view.offset-half)/1000);
        tui_put_str(sf, r, x0, base, edge, TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK));
        snprintf(edge, sizeof(edge), "%+dk", (s_hf_view.offset+half)/1000);
        tui_put_str(sf, r, x0 + w - (int)strlen(edge), base, edge,
                    TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK));
    }
}

/* The square glass, with rows to spare under what a decoder heard: how strong
   the channel has been, half a second a dot, on the range it moved over.
   Green is a carrier, yellow the half second a message landed in. */
#define SQ_LEVELS 88
EXT_RAM_BSS_ATTR static struct { uint8_t v[SQ_LEVELS], how[SQ_LEVELS]; int head, n, heard; int64_t at; uint8_t peak, hit; bool chip; fm_mode_t mode; } s_lvl;
static void sq_level_sample(void)
{
    const sig_kind_t kind = sig_kind();
    const int64_t now = esp_timer_get_time();
    const int heard = page_count();
    /* The chip that pages reads its own signal in dBm: -130 to -50 here. */
    const float dbm = s_field.trace[LS_FIELD_BINS - 1];
    const bool chip = s_lora_pager && dbm < 0.0f && dbm > -139.0f, none = !chip && kind == SIG_NONE;
    if (none || chip != s_lvl.chip || FM.mode != s_lvl.mode || now - s_lvl.at > 2000000) {
        memset(&s_lvl, 0, sizeof(s_lvl));
        s_lvl.mode = FM.mode; s_lvl.at = now; s_lvl.heard = heard; s_lvl.chip = chip;
        if (none) return;
    }
    float level = chip ? (dbm + 130.0f) / 80.0f : sig_level(kind);
    if (level < 0.0f) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    const float gate = chip || kind == SIG_CARRIER ? 0.0f : carrier_gate(kind);
    const uint8_t v = (uint8_t)(level * 255.0f);
    if (v >= s_lvl.peak) s_lvl.peak = v;
    if (gate > 0.0f && level > gate && !s_lvl.hit) s_lvl.hit = 1;
    if (heard != s_lvl.heard) { s_lvl.hit = 2; s_lvl.heard = heard; }
    if (now - s_lvl.at < 500000) return;
    s_lvl.at = now;
    s_lvl.v[s_lvl.head] = s_lvl.peak;
    s_lvl.how[s_lvl.head] = s_lvl.hit;
    s_lvl.head = (s_lvl.head + 1) % SQ_LEVELS;
    if (s_lvl.n < SQ_LEVELS) s_lvl.n++;
    s_lvl.peak = s_lvl.hit = 0;
}
static void sq_level_word(int v, char t[16])
{
    if (s_lvl.chip) snprintf(t, 16, " %d dBm ", v * 80 / 255 - 130);
    else snprintf(t, 16, " %d%% ", v * 100 / 255);
}
static void sq_level_draw(tui_surface *sf, tui_rect r)
{
    if (r.h < 3 || !s_lvl.n) return;
    static const uint8_t HUE[3] = { TUI_CYAN, TUI_GREEN | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT };
    char t[32];
    const int w = r.w - 9, h = r.h - 1, last = (s_lvl.head - 1 + SQ_LEVELS) % SQ_LEVELS;
    tui_hline(sf, r, r.x, r.y, r.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
    snprintf(t, sizeof(t), " %.4f MHz, %d s ", FM.freq_hz / 1e6, (s_lvl.n < 2 * w ? s_lvl.n : 2 * w) / 2);
    tui_put_str(sf, r, r.x + 1, r.y, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    sq_level_word(s_lvl.v[last], t);
    tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), r.y, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    int lo = 255, hi = 0;
    for (int i = 0; i < s_lvl.n; i++) {
        const int v = s_lvl.v[(last - i + SQ_LEVELS) % SQ_LEVELS];
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    /* The figure and the bars are on one scale, its ends written beside it. */
    const int top = hi <= 64 ? 64 : hi <= 128 ? 128 : 255, clear = lo + 20 + (hi - lo < 40 ? 40 : hi - lo) / 4;
    for (int c = 0; c < w; c++) {
        int up[2] = { 0, 0 }, how = 0;
        for (int k = 0; k < 2; k++) {
            const int back = 2 * (w - 1 - c) + 1 - k;
            if (back >= s_lvl.n) continue;
            const int at = (last - back + 2 * SQ_LEVELS) % SQ_LEVELS;
            up[k] = 1 + s_lvl.v[at] * (4 * h - 1) / top;
            const int was = s_lvl.how[at] ? s_lvl.how[at] : s_lvl.v[at] > clear;
            if (was > how) how = was;
        }
        for (int y = 0; y < h; y++) {
            const uint8_t b = (up[0] > 4 * y ? ls_braille_column((unsigned)(up[0] - 4 * y), 0) : 0) |
                              (up[1] > 4 * y ? ls_braille_column((unsigned)(up[1] - 4 * y), 1) : 0);
            if (b) ls_braille_put(sf, r, r.x + 1 + c, r.y + h - y, (int16_t)(0x2800 | b), TUI_ATTR(HUE[how], TUI_BLACK));
        }
    }
    sq_level_word(top, t);
    tui_put_str(sf, r, r.x + r.w - 8, r.y + 1, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    sq_level_word(0, t);
    tui_put_str(sf, r, r.x + r.w - 8, r.y + h, t, TUI_ATTR(TUI_CYAN, TUI_BLACK));
}

/* With no radio: the band as it was last heard, or what this page reads and
   where, so the choice of a radio can be made. */
static void sq_dead_draw(tui_surface *sf, tui_rect r)
{
    if (r.h < 4 || ls_sq_band_last(sf, r)) return;
    const char *what = FM.mode == FM_MODE_POCSAG ? "POCSAG pagers" : FM.mode == FM_MODE_FLEX ? "FLEX pagers"
                     : FM.mode == FM_MODE_ACARS ? "messages from aircraft" : FM.mode == FM_MODE_AIS ? "ships and their course"
                     : FM.mode == FM_MODE_APRS ? "ham stations and trackers" : "weather and civil alerts";
    char t[40];
    tui_put_str(sf, r, r.x + 1, r.y + 1, "READS", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, r, r.x + 11, r.y + 1, ls_tr(what), TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, r, r.x + 1, r.y + 2, "ON", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    snprintf(t, sizeof(t), "%.4f MHz", FM.freq_hz / 1e6);
    tui_put_str(sf, r, r.x + 11, r.y + 2, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    if (r.h < 5) return;
    tui_put_str(sf, r, r.x + 1, r.y + 3, "WITH", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, r, r.x + 11, r.y + 3, FM.mode == FM_MODE_POCSAG ? "RTL-SDR, HackRF or a LoRa radio" : "RTL-SDR or HackRF", TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
}

/* Portrait stacks the glass; landscape has width to spare and no height, so
   the readouts stand in a column beside the figures instead of under them. */
static void draw_lcd(tui_surface *sf, tui_rect r)
{
    const bool wide = ls_tui_is_wide() && !ls_tui_is_square() && !s_band_beside;
    const char *receiver = s_lora_pager ? NULL : receiver_text();
    const sig_kind_t kind = sig_kind();
    const carrier_t car = carrier_state(kind);
    const bool open = car.open;
    const uint8_t good = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t val  = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim  = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    const uint8_t warn = TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK);
    const uint8_t key  = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    char buf[32];

    if (r.w < 20 || r.h < 5) { draw_vfo(sf, r); return; }
    ls_radio_glass_bezel(sf, r, s_freq_keyboard ? "ENTER FREQUENCY" : "RECEIVER");
    const int x0 = r.x + 2, iw = r.w - 4;
    int y = r.y + 1;
    const int last = r.y + r.h - 2;

    if (receiver) s_glass.hold = 0.0f;
    if (kind != s_sig_kind) { s_glass.hold = 0.0f; s_sig_kind = kind; }
    ls_radio_glass_sample(&s_glass, receiver || kind == SIG_NONE ? 0.0f : sig_level(kind));

    lcd_rail(sf, r, x0, y, iw);
    y++;

    /* The carrier, as big as the glass will carry it. While a frequency is
       being typed the figures are the entry - that is what the radio this
       copies does - and the carrier it is still listening to moves to the
       line underneath, which also carries the step and the lock. */
    const uint32_t hz = FM.freq_hz;
    const int fig_w = wide ? (iw * 2) / 3 : iw;
    /* Landscape's glass is as tall as the deck leaves it (see draw), and the
       figures used to need a blank row over them as well as their five, with
       the meter's row under them, so landscape never had them. Here the
       meter's row, then the gate's, are kept under the figures, and the blank
       row goes before the figures do. Short of six rows it keeps the one-line
       dial. */
    int below = 0;
    bool gap = true;
    if (wide) {
        const int rows = last - y + 1;
        if (rows >= LS_RADIO_FIG_H + 1) {
            below = rows >= LS_RADIO_FIG_H + 2 ? 2 : 1;
            gap = rows >= LS_RADIO_FIG_H + below + 1;
        }
    }
    if (ls_tui_is_square() || (s_band_on && r.h < 14)) gap = false;
    const tui_rect fig_r = tui_rect_make(r.x, r.y, r.w, r.h - below);
    y = ls_radio_glass_figures(&s_glass, sf, fig_r, y, hz,
                               s_freq_keyboard ? s_freq_entry : NULL, s_blink, wide, gap);
    ls_radio_glass_wipe(&s_glass, sf, r, r.y + 2, y, (int)FM.mode);

    char lr_loss[32] = "";
    if (FM.lr_iq_active)
        LS_SNPRINTF(t_scr_fm_lr_iq_lost_lu_2, lr_loss, sizeof(lr_loss), "%s IQ lost %lu gaps %lu",
                 FM.lr_sx ? "SX" : "LR", (unsigned long)FM.lr_lost_pairs, (unsigned long)FM.lr_gaps);

    /* The readouts: beside the figures in landscape, under them otherwise. */
    int rx = wide ? x0 + fig_w + 2 : x0;
    int ry = wide ? r.y + 2 : y;
    const int rw = wide ? x0 + iw - rx : iw;
    if (rw >= 16 && ry <= last) {
        if (s_freq_keyboard) {
            snprintf(buf, sizeof(buf), "%u.%04u MHz",
                     (unsigned)(hz / 1000000u), (unsigned)((hz % 1000000u) / 100u));
            tui_put_str(sf, r, rx, ry, ls_tr("RX"), key);
            tui_put_str(sf, r, rx + 3, ry, buf, val);
        } else if (hf_on()) {
            /* HF reads to the 10 Hz: the figures stop at 100 Hz. */
            tune_step_label(buf, sizeof(buf));
            int x = kv(sf, r, rx, ry, "STEP", buf, val);
            snprintf(buf, sizeof(buf), "%.2f kHz", FM.freq_hz / 1e3);
            if (x + 16 <= rx + rw) x = kv(sf, r, x, ry, "DIAL", buf, val);
            if (x + 10 <= rx + rw && lakeshark_fm_frequency_locked())
                kv(sf, r, x, ry, "LOCK", "ON", good);
        } else {
            tune_step_label(buf, sizeof(buf));
            int x = kv(sf, r, rx, ry, "STEP", buf, val);
            const uint32_t lock_hz = lakeshark_fm_frequency_lock_hz();
            if (lock_hz) snprintf(buf, sizeof(buf), "%.4f", lock_hz / 1e6);
            else snprintf(buf, sizeof(buf), "FREE");
            if (x + 12 <= rx + rw) x = kv(sf, r, x, ry, "LOCK", buf,
                                          lock_hz ? good : dim);
            /* The carrier A swaps with, which until now only the scanner's
               panel ever showed; a handheld prints both. */
            snprintf(buf, sizeof(buf), "%u.%04u", (unsigned)(s_standby / 1000000u),
                     (unsigned)((s_standby % 1000000u) / 100u));
            if (x + 13 <= rx + rw) kv(sf, r, x, ry, "B", buf, dim);
        }
        ry++;

        /* CARRIER blinks while it is open, so a burst and a held carrier are
           not the same steady word. A mode with no squelch says whether its
           quieting finds a carrier, or that nothing is gated (carrier_state). */
        const char *carrier_key = receiver ? "CARRIER" : car.key;
        const char *carrier = receiver ? receiver : car.word;
        /* HF: the meter and the band say what CARRIER would, so the row goes -
           unless the receiver has something wrong to
           report, which always gets its row. */
        /* No dongle: say so where CARRIER OFFLINE was, and offer the LoRa
           chip when it can take this mode and frequency. */
        const int missing = ls_rsel_sdr_missing_draw(sf, r, rx, ry, rw,
                                                     last - ry >= 2 ? 3 : last - ry + 1, fm_job(),
                                                     lr_offer());
        if (missing) ry += missing;
        else if (!hf_on() || receiver) {
            int x = kv(sf, r, rx, ry, carrier_key, carrier,
                       receiver ? warn : car.lit ? good : dim);
            if (open && ((s_blink / 12) & 1))
                tui_put_char(sf, r, x - 2, ry, LS_TUI_SHADE_FULL, good);
            if (!wide && !hf_on()) {
                snprintf(buf, sizeof(buf), "%lu B/s", (unsigned long)FM.iq_bytes_sec);
                kv(sf, r, x, ry, "IQ", buf, val);
            }
            ry++;
        }
        if (hf_on() && ry <= last) { draw_hf_line(sf, r, rx, ry, rw); ry++; }
        if (ry <= last) {
            if (wide && !hf_on() && !missing) {
                snprintf(buf, sizeof(buf), "%lu B/s", (unsigned long)FM.iq_bytes_sec);
                kv(sf, r, rx, ry, "IQ", buf, val);
                ry++;
            }
        }
        /* A row only for what there is to say: with no tone gate and no
           pager running this line would be blank, and a blank line is the
           hole the trace below would rather have. */
        if (ry <= last && draw_extra(sf, r, rx, ry, false) > rx) ry++;
        /* Landscape's left column is the figures and the meter: LR's loss
           count goes under the readouts instead. */
        if (wide && lr_loss[0] && ry <= last) { tui_put_str(sf, r, rx, ry++, lr_loss, dim); lr_loss[0] = 0; }
        if (!wide) y = ry;
    }

    if (s_freq_invalid) {
        const int n = (int)strlen("INVALID RANGE");
        tui_put_str(sf, r, x0 + iw - n, wide ? last : r.y + 1, ls_tr("INVALID RANGE"),
                    ((s_blink / 8) & 1) ? warn : LS_ATTR_DIM);
    }

    if (lr_loss[0] && y <= last - below) tui_put_str(sf, r, x0, y++, lr_loss, dim);

    /* The meter last, against the bottom rule, where the eye expects an
       instrument on a radio, with the trace in whatever is left between the
       readouts and it. */
    const int meter_rows = (last - y) >= 5 ? 2 : 1;
    /* The row under it is the squelch gate's. A landscape glass that gave
       that row to the figures puts the meter on its last row instead. */
    const bool gate_room = below != 1 && last - y >= meter_rows;
    int meter_y = last - meter_rows + (gate_room ? 0 : 1);
    if (meter_y < y) meter_y = y;
    /* One row of breathing room before the meter below, none before this:
       `y` is the row right after the readouts, and the trace starts there
       rather than leaving it as a blank line nothing else claims. */
    int trace_h = meter_y - y - 1;
    /* The desk's glass is tall: the activity trace keeps more history rows. */
    if (trace_h > (ls_tui_compact() ? 16 : 6)) trace_h = ls_tui_compact() ? 16 : 6;
    /* With the band view up, the history under it says this and more. */
    if (!s_band_on && trace_h >= 2 && iw > 26) {
        int tw = (wide ? fig_w : iw) - 10;
        if (tw > LS_RADIO_TRACE_N) tw = LS_RADIO_TRACE_N;
        const int ty = y;
        tui_put_str(sf, r, x0, ty, ls_tr("ACT"),
                    TUI_ATTR(TUI_CYAN, TUI_BLACK));
        for (int x = 0; x < tw; ++x)
            tui_put_char(sf, r, x0 + 4 + x, ty + trace_h - 1, '-', LS_ATTR_DIM);
        ls_radio_glass_trace(&s_glass, sf, r, x0 + 4, ty, tw, trace_h, sig_gate(kind));
    }
    if (meter_y + meter_rows - 1 <= last)
        /* Landscape's tone/IQ readouts own the right column, including
           the rows shared with the meter. Never paint across that column.
           The gate is drawn only where there is a squelch to mark. */
        ls_radio_glass_meter(&s_glass, sf, r, x0, meter_y, wide ? fig_w : iw, meter_rows,
                             kind == SIG_NONE ? 0.0f : sig_level(kind),
                             kind != SIG_NONE, open,
                             gate_room && meter_y + meter_rows <= last && mode_has_squelch(),
                             sig_gate(kind), "SQL");
    /* With one meter row, put the threshold on the scale itself. */
    if (ls_tui_is_wide() && !gate_room && meter_y<=last && mode_has_squelch() && kind!=SIG_NONE && fig_w>10) {
        int x=(int)(sig_gate(kind)*(fig_w-10));
        if (x<0) x=0;
        if (x>=fig_w-10) x=fig_w-11;
        tui_put_char(sf,r,x0+4+x,meter_y,'^',TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    }
}

/* ========================================================== THE DECK === */

/* THE CONTROLS, AT THE SIZE OF A CONTROL.

   One card a setting: its name and its value on one line at the top left,
   where three cards read as a column of aligned readouts, and under them a
   bar that shows where the value sits in its range with the minus and plus
   keys at the end of it. The keys keep the dithered field every other button
   on this firmware has - a key with no surface is not a key - and they are
   five columns by however many rows the card has, which is a thumb and not a
   slab. Nothing floats: the bar fills the width between the label and the
   keys, so there is no empty middle for the eye to fall into. */
static void step_card(ls_radio_card_t *out, char value[16], int i, uint8_t hue)
{
    static const char *const NAME[N_STEP] = { "VOLUME", "GAIN dB", "SQUELCH" };
    static const int ITEM[N_STEP] = { 1, 2, 3 };
    const float fraction = step_value(i, value, 16);
    const ls_quick_t *q = &QUICK[ITEM[i]];
    *out = (ls_radio_card_t){
        .label = i == 1 && !fm_sdr_gain() ? "GAIN" : NAME[i], .value = value, .hue = hue,
        .live = i != 2 || mode_has_squelch(),
        /* Every card's bar sets its value (step_touch, step_follow). The
           desk's one-row form drops the travel of a card that says it
           cannot, which left FM's sliders there drawn but dead. */
        .settable = true,
        .frac = fraction,
        .key_down = q->key_down, .key_up = q->key,
        .flash_down = s_step_flash == i && !s_step_flash_up && s_step_flash_ttl > 0,
        .flash_up = s_step_flash == i && s_step_flash_up && s_step_flash_ttl > 0
    };
}
static void step_rects(int i, const ls_radio_card_t *card)
{
    s_step_down[i] = card->down; s_step_up[i] = card->up;
    s_step_value[i] = card->value_rect; s_step_bar[i] = card->bar;
}
static void draw_step_card(tui_surface *sf, tui_rect b, int i, uint8_t hue)
{
    ls_radio_card_t card;
    char value[16];
    step_card(&card, value, i, hue);
    ls_radio_vfo_card_draw(sf, b, &card);
    step_rects(i, &card);
}
/* The three as one strip with one slider (ls_levels_draw). */
static ls_levels_t s_levels;
static void draw_step_strip(tui_surface *sf, tui_rect a, const uint8_t hue[N_STEP])
{
    ls_radio_card_t c[N_STEP];
    char value[N_STEP][16];
    for (int i = 0; i < N_STEP; i++) step_card(&c[i], value[i], i, hue[i]);
    ls_levels_draw(&s_levels, sf, a, c, N_STEP);
    for (int i = 0; i < N_STEP; i++) step_rects(i, &c[i]);
    s_step_box[s_levels.sel] = a;
}

/* Upright: a framed card each, a fingertip apart (ls_level_stack). Where not
   all of them have room for that, the volume and the squelch stay, or the gain
   in a mode with no squelch, and OPTIONS has the other. */
static bool s_gain_away;                 /* the last page drew no GAIN */
static bool s_gain_key;                  /* so the key under the band picture, idle without an AGC, has it */
static void draw_step_stack(tui_surface *sf, tui_rect a, const uint8_t hue[N_STEP])
{
    int order[N_STEP] = { 0, 2, 1 };
    if (!mode_has_squelch()) { order[1] = 1; order[2] = 2; }
    int h, gap;
    const int n = ls_level_stack(a.h, N_STEP, 9, &h, &gap);
    const int y = a.y + (a.h - n * h - (n - 1) * gap) / 2;
    s_gain_away = fm_sdr_gain();
    for (int k = 0; k < n; k++) {
        const int i = order[k];
        if (i == 1) s_gain_away = false;
        s_step_box[i] = tui_rect_make(a.x, y + k * (h + gap), a.w, h);
        draw_step_card(sf, s_step_box[i], i, hue[i]);
    }
}

/* The keypad that takes the deck's place. Keys carry the same dithered
   surface as every other button, and the figure on them is drawn at the size
   of the key - a digit the width of a fingertip, not a letter lost in a
   slab - with the plain character kept in the corner the way the bar keeps
   its shortcut badges. */
static void draw_key(tui_surface *sf, tui_rect k, const char *cap, char badge,
                     uint8_t hue, bool strong)
{
    ls_freq_key_draw(sf, k, cap, badge, hue, strong);
}

/* The relocated keyboard/keypad toggle: a key like any other, filled and
   bordered the same way, in its own colour so it is not mistaken for a view
   tab or a control. The keypad's CANCEL and the memories' DONE are the way
   back, so it is not drawn while either is open. */
static bool deck_taken(void) { return s_freq_keyboard || s_mem_open; }
static void draw_kbd_toggle(tui_surface *sf, tui_rect r)
{
    if (r.w < 4 || r.h < 1) { s_kbd_btn = tui_rect_make(0, -1, 0, 0); return; }
    s_kbd_btn = r;
    draw_key(sf, r, r.w >= 10 ? "KEYBOARD" : "KEYPAD", 0, TUI_MAGENTA, false);
}

static void draw_keypad(tui_surface *sf, tui_rect area)
{
    ls_freq_pad_draw(sf, area, s_freq_entry, s_freq_invalid, s_blink,
                     s_freq_key, s_freq_action);
}

/* ===================================================== THE MODE STRIP == */

/* MODE AND FILTER ON THE FACE, NOT IN A MENU.

   A receiver's mode switch is on its front panel: the eight demodulators sit
   in a row under TUNE, the one in use lit, and a tap changes mode on the
   frequency the dial is on. Under them the filter - the width in the middle
   (a tap lists them all), narrower and wider either side, held at the ends -
   and AGC. A key the radio in use cannot act on is drawn grey, and the
   width it shows says why ("FIXED": the SDR's NFM channel is one width). */

static bool lr_in_use(void) { return !fm_sdr_gain(); }

/* NULL where the filter can move. */
static const char *filter_why_not(int rx)
{
    if (rx < 0) return "no filter in this mode";
    if (fm_rx_filter_count(rx) < 2) return "one width";
    if (rx == FM_RX_NFM && !lr_in_use()) return "fixed on the SDR";
    return NULL;
}

/* AGC is the HF demodulator's: the whole AM family, except plain AM on the
   LR2021, which runs the chip path's own AM detector. */
static bool agc_live(int rx)
{
    return rx >= FM_RX_AM && !(rx == FM_RX_AM && lr_in_use());
}

static void filter_step(int direction)
{
    const int rx = rx_now();
    if (!filter_why_not(rx)) fm_rx_filter_move(rx, direction);
}

/* The F key: one wider, and from the widest back to the narrowest. */
static void filter_cycle(void)
{
    const int rx = rx_now();
    if (filter_why_not(rx)) return;
    const int n = fm_rx_filter_count(rx);
    fm_rx_set_filter_index(rx, (fm_rx_filter_index(rx) + 1) % n);
}

static void filter_picked(int index)
{
    const int rx = rx_now();
    if (index >= 0 && !filter_why_not(rx)) fm_rx_set_filter_index(rx, index);
}

static void open_filter_picker(void)
{
    const int rx = rx_now();
    if (filter_why_not(rx)) return;
    char title[24];
    snprintf(title, sizeof(title), "%s FILTER", fm_rx_label_now(rx));
    ls_picker_open(title, filter_picked);
    const int n = fm_rx_filter_count(rx), cur = fm_rx_filter_index(rx);
    for (int i = 0; i < n; ++i) {
        char w[16];
        fm_rx_filter_label(fm_rx_filter_at(rx, i), w, sizeof(w));
        ls_picker_add(w, i == 0 ? "narrowest" : i == n - 1 ? "widest" : "");
        if (i == cur) ls_picker_kind(i, LS_PICK_SET, true);
    }
}

/* The G key and the AGC key: FAST, SLOW, OFF and round. */
static void agc_cycle(void)
{
    if (agc_live(rx_now())) fm_hf_set_agc((fm_hf_get()->agc + 1) % 3);
}

static void filter_word(int rx, char *out, size_t n)
{
    if (rx < 0) snprintf(out, n, "--");
    else if (rx == FM_RX_NFM && !lr_in_use()) snprintf(out, n, "FIXED");
    else fm_rx_filter_label(fm_rx_filter_hz(rx), out, n);
}

static void agc_word(int rx, char *out, size_t n)
{
    if (agc_live(rx)) snprintf(out, n, "AGC %s", fm_hf_agc_label(fm_hf_get()->agc));
    else snprintf(out, n, "AGC --");
}

/* A key as draw_key draws it, or, where it cannot act, grey with its words
   dim: still there to read, plainly not there to press. */
static void rx_key(tui_surface *sf, tui_rect k, const char *cap, uint8_t hue,
                   bool on, bool live)
{
    draw_key(sf, k, cap, 0, live ? hue : (TUI_BLACK | TUI_BRIGHT), live && on);
    if (live || ls_tui_compact() || k.w < 3 || k.h < 1) return;
    cap = ls_tr(cap);
    const int n = (int)strlen(cap);
    tui_put_str(sf, k, k.x + (k.w - n) / 2, k.y + (k.h - 1) / 2, cap, LS_ATTR_DIM);
}

static void draw_rx_modes(tui_surface *sf, tui_rect r)
{
    const int rx = rx_now();
    for (int i = 0; i < FM_RX_COUNT; ++i) {
        const int x0 = r.x + r.w * i / FM_RX_COUNT, x1 = r.x + r.w * (i + 1) / FM_RX_COUNT;
        const tui_rect k = tui_rect_make(x0, r.y, x1 - x0 - 1, r.h);
        s_rx_key[i] = k;
        draw_key(sf, k, fm_rx_label_now(i), 0, RX_HUE[i], i == rx);
        /* The mode in use is lit, a lamp across the key's middle row: a
           heavier field alone did not tell it from its neighbours. */
        if (i != rx || ls_tui_compact() || k.w < 3 || k.h < 1) continue;
        const char *cap = ls_tr(fm_rx_label_now(i));
        const int y = k.y + (k.h - 1) / 2;
        const uint8_t lit = TUI_ATTR(TUI_BLACK, RX_HUE[i] | TUI_BRIGHT);
        for (int c = k.x; c < k.x + k.w; ++c) tui_put_char(sf, k, c, y, ' ', lit);
        tui_put_str(sf, k, k.x + (k.w - (int)strlen(cap)) / 2, y, cap, lit);
    }
}

/* < WIDTH > and, where there is room, AGC beside them. */
static void draw_rx_filter(tui_surface *sf, tui_rect r, bool agc)
{
    const int rx = rx_now();
    const bool live = !filter_why_not(rx);
    const uint8_t hue = rx >= 0 ? RX_HUE[rx] : TUI_WHITE;
    const int at = rx >= 0 ? fm_rx_filter_index(rx) : 0;
    const int n = rx >= 0 ? fm_rx_filter_count(rx) : 0;
    const int aw = agc ? r.w * 3 / 10 : 0;
    const int fw = r.w - aw;
    const int kw = fw >= 30 ? 7 : fw >= 18 ? 5 : 4;
    s_flt_key[0] = tui_rect_make(r.x, r.y, kw - 1, r.h);
    s_flt_key[1] = tui_rect_make(r.x + kw, r.y, fw - 2 * kw - 1, r.h);
    s_flt_key[2] = tui_rect_make(r.x + fw - kw, r.y, kw - 1, r.h);
    char w[16], cap[32];
    filter_word(rx, w, sizeof(w));
    if (s_flt_key[1].w >= (int)strlen(w) + 9) snprintf(cap, sizeof(cap), "FILTER %s", w);
    else snprintf(cap, sizeof(cap), "%s", w);
    rx_key(sf, s_flt_key[0], "<", hue, false, live && at > 0);
    rx_key(sf, s_flt_key[1], cap, hue, false, live);
    rx_key(sf, s_flt_key[2], ">", hue, false, live && at < n - 1);
    s_agc_key = tui_rect_make(0, -1, 0, 0);
    if (aw > 0) {
        s_agc_key = tui_rect_make(r.x + fw + 1, r.y, aw - 1, r.h);
        char a[16];
        agc_word(rx, a, sizeof(a));
        rx_key(sf, s_agc_key, a, TUI_WHITE, false, agc_live(rx));
    }
}

/* Landscape: the strip beside TUNE, a title row over three-row keys. */
static void draw_rx_wide(tui_surface *sf, tui_rect r)
{
    if (r.w < 40 || r.h < 4) return;
    const int fw = r.w * 3 / 10;
    const uint8_t title = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    tui_put_str(sf, r, r.x, r.y, ls_tr("MODE"), title);
    tui_put_str(sf, r, r.x + r.w - fw, r.y, ls_tr("FILTER"), title);
    draw_rx_modes(sf, tui_rect_make(r.x, r.y + 1, r.w - fw - 1, r.h - 1));
    draw_rx_filter(sf, tui_rect_make(r.x + r.w - fw, r.y + 1, fw, r.h - 1), false);
}

/* The desk: one row of one-row keys, as its TUNE row is. */
static void draw_rx_row(tui_surface *sf, tui_rect r)
{
    const int rx = rx_now();
    const bool live = !filter_why_not(rx);
    const int at = rx >= 0 ? fm_rx_filter_index(rx) : 0;
    const int n = rx >= 0 ? fm_rx_filter_count(rx) : 0;
    const uint8_t title = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    int x = r.x;
    tui_put_str(sf, r, x, r.y, ls_tr("MODE"), title);
    x += (int)strlen(ls_tr("MODE")) + 1;
    for (int i = 0; i < FM_RX_COUNT; ++i) {
        const ls_btn_t b = { .label = fm_rx_label_now(i), .on = i == rx };
        const int w = ls_key1_draw(sf, r, x, r.y, &b, false);
        s_rx_key[i] = tui_rect_make(x, r.y, w, 1);
        x += w + 1;
    }
    x += 1;
    tui_put_str(sf, r, x, r.y, ls_tr("FILTER"), title);
    x += (int)strlen(ls_tr("FILTER")) + 1;
    char w[16], a[16];
    filter_word(rx, w, sizeof(w));
    agc_word(rx, a, sizeof(a));
    const ls_btn_t keys[4] = {
        { .label = "<", .dim = !(live && at > 0) },
        { .label = w, .dim = !live },
        { .label = ">", .dim = !(live && at < n - 1) },
        { .label = a, .dim = !agc_live(rx) },
    };
    for (int i = 0; i < 4; ++i) {
        if (i == 3) x += 1;
        /* AGC whole or not at all: a small window keeps it in OPTIONS. */
        if (i == 3 && x + ls_key1_width(&keys[i]) > r.x + r.w) break;
        const int kw = ls_key1_draw(sf, r, x, r.y, &keys[i], false);
        const tui_rect k = tui_rect_make(x, r.y, kw, 1);
        if (i < 3) s_flt_key[i] = k; else s_agc_key = k;
        x += kw + 1;
    }
}

/* A tap on the strip or the filter keys; false off them. */
static bool rx_touch(int col, int row)
{
    for (int i = 0; i < FM_RX_COUNT; ++i)
        if (tui_rect_contains(s_rx_key[i], col, row)) { choose_rx(i); return true; }
    if (tui_rect_contains(s_flt_key[0], col, row)) { filter_step(-1); return true; }
    if (tui_rect_contains(s_flt_key[1], col, row)) { open_filter_picker(); return true; }
    if (tui_rect_contains(s_flt_key[2], col, row)) { filter_step(1); return true; }
    if (tui_rect_contains(s_agc_key, col, row)) { agc_cycle(); return true; }
    return false;
}

static void rx_strip_forget(void)
{
    for (int i = 0; i < FM_RX_COUNT; ++i) s_rx_key[i] = tui_rect_make(0, -1, 0, 0);
    for (int i = 0; i < 3; ++i) s_flt_key[i] = tui_rect_make(0, -1, 0, 0);
    s_agc_key = tui_rect_make(0, -1, 0, 0);
}

/* ====================================================== THE BAND VIEW == */

/* Where the demodulator listens with filter width `w`, from the dial. */
static void rx_passband(int rx, uint32_t w, int32_t *lo, int32_t *hi)
{
    const fm_hf_settings_t *h = fm_hf_get();
    *lo = *hi = 0;
    if (rx == FM_RX_WFM) { *lo = -100000; *hi = 100000; }
    else if (rx == FM_RX_NFM) { *hi = lr_in_use() ? (int32_t)w / 2 : 10000; *lo = -*hi; }   /* the SDR's one filter, fm_dsp.c */
    else if (rx >= FM_RX_AM) {
        hf_demod_passband((hf_demod_mode_t)fm_rx_demod(rx), w, lo, hi);
        *lo += h->rit_hz; *hi += h->rit_hz;
    }
}

EXT_RAM_BSS_ATTR static fm_band_mark_t s_marks[FM_MEMORIES];
static fm_band_rx_t band_rx(void)
{
    const int rx = rx_now();
    fm_band_rx_t b = { .bottom = s_picture_bottom, .dial_hz = FM.freq_hz, .hue = rx >= 0 ? RX_HUE[rx] : TUI_YELLOW, .mode = mode_word(),
                       .snap_hz = tune_step_hz(), .lr = lr_in_use(), .marks = s_marks };
    if (shortwave_deaf()) { b.deaf = SHORTWAVE_DEAF; b.way_out = "It hears 24 MHz and up. Tap for its bands."; }
    if (rx >= 0) rx_passband(rx, fm_rx_filter_hz(rx), &b.lo, &b.hi);
    if (!filter_why_not(rx)) {
        /* An edge has a grip where another width would move it. */
        int32_t l0, h0, l1, h1;
        rx_passband(rx, fm_rx_filter_at(rx, 0), &l0, &h0);
        rx_passband(rx, fm_rx_filter_at(rx, fm_rx_filter_count(rx) - 1), &l1, &h1);
        b.grip_lo = l0 != l1; b.grip_hi = h0 != h1;
    }
    for (int i = 0; i < FM_MEMORIES; i++) {
        const fm_memory_t *m = fm_memory_at(i);
        if (m->hz) s_marks[b.n_marks++] = (fm_band_mark_t){ m->hz, (uint8_t)(i + 1), RX_HUE[m->rx] };
    }
    return b;
}

/* The listed width whose edge is nearest where the finger holds it. */
static void band_edge(int32_t at)
{
    const int rx = rx_now();
    if (filter_why_not(rx)) return;
    int best = -1;
    int64_t near = INT64_MAX;
    for (int i = 0; i < fm_rx_filter_count(rx); i++) {
        int32_t e[2];
        rx_passband(rx, fm_rx_filter_at(rx, i), &e[0], &e[1]);
        for (int k = 0; k < 2; k++) {
            const int64_t d = e[k] > at ? (int64_t)e[k] - at : (int64_t)at - e[k];
            if ((e[k] < 0) == (at < 0) && d < near) { near = d; best = i; }
        }
    }
    if (best >= 0 && best != fm_rx_filter_index(rx)) fm_rx_set_filter_index(rx, best);
}

static void band_act(fm_band_act_t a)
{
    if (a.did == FM_BAND_EDGE && !a.done) band_edge(a.hz);
    else if (a.did == FM_BAND_GATE && !a.done && mode_has_squelch()) {
        int sql = (int)(a.level * 100.0f + 0.5f);
        if (FM.mode != FM_MODE_AM)
            sql = fm_squelch_setting(FM.mode == FM_MODE_WFM, 1.0f - a.level);
        set_squelch(sql);
    }
}

/* Its title rule, the picture, and the history under it where it fits. */
static void draw_band(tui_surface *sf, tui_rect r)
{
    const fm_band_rx_t b = band_rx();
    const uint8_t rule = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    char t[24];
    for (int x = 0; x < r.w; x++) tui_put_char(sf, r, r.x + x, r.y, '=', rule);
    tui_put_str(sf, r, r.x + 3, r.y, ls_tr(" BAND "), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    uint32_t at=fm_band_pending();
    if (at) {
        snprintf(t,sizeof(t)," MARK %u.%06u ",(unsigned)(at/1000000),(unsigned)(at%1000000));
        tui_put_str(sf,r,r.x+11,r.y,t,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    }
    const uint32_t span = fm_band_span();
    snprintf(t, sizeof(t), span < 10000 ? " %.1f kHz " : " %.0f kHz ", span / 1e3);
    tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const int hist = r.h >= 17 ? 5 : r.h >= 13 ? 4 : 0;
    fm_band_draw(sf, tui_rect_make(r.x, r.y + 1, r.w, r.h - 1 - hist), &b);
    if (!hist) return;
    char sql[16];
    squelch_text(sql, sizeof(sql));
    fm_band_history(sf, tui_rect_make(r.x, r.y + r.h - hist, r.w, hist), b.hue, mode_has_squelch(),
                    sig_gate(sig_kind()), sql);
}

/* ------------------------------------------------------------ memories -- */

enum { MEM_RECALL, MEM_STORE, MEM_ERASE };
static uint8_t s_mem_do;
static tui_rect s_mem_key[FM_MEMORIES], s_mem_act[4];
static tui_rect s_band_key[5];           /* span down, span up, filter, AGC, memory */

static void mem_keep(int i)
{
    const int rx = rx_now();
    if (rx < 0) return;
    fm_memory_t m = { .hz = FM.freq_hz, .rx = (uint8_t)rx, .filter = (uint8_t)fm_rx_filter_index(rx),
                      .cw_lower = fm_hf_get()->cw_lower };
    /* What the station calls itself, or the band it is in. */
    const int b = fm_hf_band_find(FM.freq_hz);
    char said[32] = "";
    if (rx == FM_RX_WFM) fm_rds_station(said, sizeof(said));
    else if (b >= 0) snprintf(said, sizeof(said), "%s", fm_hf_band(b)->name);
    snprintf(m.name, sizeof(m.name), "%.8s", said);
    fm_memory_set(i, &m);
}

static void mem_recall(int i)
{
    const fm_memory_t *m = fm_memory_at(i);
    if (!m || !m->hz) return;
    scan_engine_stop();
    fm_rx_set_filter_index(m->rx, m->filter);
    if (rx_now() != m->rx) (void)choose_rx(m->rx);
    if (m->rx == FM_RX_CW) fm_hf_set_cw_lower(m->cw_lower);
    (void)tune_to(m->hz);
}

/* A mode and a frequency together, as a memory sets them. */
static void go_rx(int rx, uint32_t hz)
{
    scan_engine_stop();
    if (rx_now() != rx) (void)choose_rx(rx);
    (void)tune_to(hz);
}

static void mem_press(int i)
{
    const fm_memory_t *m = fm_memory_at(i);
    if (!m) return;
    if (s_mem_do == MEM_ERASE) { if (m->hz) fm_memory_set(i, NULL); }
    else if (s_mem_do == MEM_STORE || !m->hz) mem_keep(i);
    else mem_recall(i);
    s_mem_do = MEM_RECALL;
}

static void draw_memories(tui_surface *sf, tui_rect r)
{
    const bool small = ls_tui_compact();
    const int cols = r.w >= 90 ? 6 : r.w >= 40 ? 3 : 2, rows = (FM_MEMORIES + cols - 1) / cols;
    const int act_h = small ? 1 : 3;
    int kh = (r.h - act_h - (small ? 0 : 1)) / rows;
    if (kh > 6) kh = 6;
    if (kh < 1) return;
    for (int i = 0; i < FM_MEMORIES; i++) {
        const fm_memory_t *m = fm_memory_at(i);
        const int x0 = r.x + r.w * (i % cols) / cols, x1 = r.x + r.w * (i % cols + 1) / cols;
        const tui_rect k = tui_rect_make(x0, r.y + i / cols * kh, x1 - x0 - 1, kh);
        s_mem_key[i] = k;
        const bool here = m->hz && m->hz == FM.freq_hz && m->rx == rx_now();
        const uint8_t hue = m->hz ? RX_HUE[m->rx] : TUI_BLACK | TUI_BRIGHT;
        char f[24], w[24];
        if (m->hz >= 30000000u) snprintf(f, sizeof(f), "%.4f", m->hz / 1e6);
        else snprintf(f, sizeof(f), "%.2f", m->hz / 1e3);
        snprintf(w, sizeof(w), "%s %s", fm_rx_label(m->rx), m->name);
        if (small || kh < 4) {
            char one[40];
            snprintf(one, sizeof(one), "M%d %s", i + 1, m->hz ? f : ls_tr("empty"));
            draw_key(sf, k, one, 0, hue, here);
            continue;
        }
        draw_key(sf, k, "", 0, hue, here);
        char n[8];
        snprintf(n, sizeof(n), " M%d ", i + 1);
        tui_put_str(sf, k, k.x + 1, k.y, n, TUI_ATTR((m->hz ? hue : TUI_WHITE) | TUI_BRIGHT, TUI_BLACK));
        const int y = k.y + (kh - 2) / 2;
        if (!m->hz) { tui_put_str(sf, k, k.x + (k.w - 5) / 2, y, ls_tr("empty"), LS_ATTR_DIM); continue; }
        tui_put_str(sf, k, k.x + (k.w - (int)strlen(f)) / 2, y, f, TUI_ATTR(here ? TUI_BLACK : TUI_WHITE | TUI_BRIGHT, here ? hue | TUI_BRIGHT : TUI_BLACK));
        tui_put_str(sf, k, k.x + (k.w - (int)strlen(w)) / 2, y + 1, w, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    }
    static const char *const ACT[4] = { "STORE", "ERASE", "FREQS", "DONE" };
    static const uint8_t HUE[4] = { TUI_GREEN, TUI_RED, TUI_YELLOW, TUI_CYAN };
    const int y = r.y + r.h - act_h;
    for (int i = 0; i < 4; i++) {
        const int x0 = r.x + r.w * i / 4, x1 = r.x + r.w * (i + 1) / 4;
        s_mem_act[i] = tui_rect_make(x0, y, x1 - x0 - 1, act_h);
        rx_key(sf, s_mem_act[i], ACT[i], HUE[i], (i == 0 && s_mem_do == MEM_STORE) || (i == 1 && s_mem_do == MEM_ERASE), true);
    }
}

static void mem_act(int i)
{
    if (i == 0) s_mem_do = s_mem_do == MEM_STORE ? MEM_RECALL : MEM_STORE;
    else if (i == 1) s_mem_do = s_mem_do == MEM_ERASE ? MEM_RECALL : MEM_ERASE;
    else if (i == 2) (void)ls_app_open_id("freqs");
    else s_mem_open = false;
}

static void mem_toggle(void)
{
    s_mem_open = !s_mem_open;
    s_mem_do = MEM_RECALL;
    s_freq_keyboard = false;
}

static bool mem_touch(int col, int row)
{
    for (int i = 0; i < FM_MEMORIES; i++) if (tui_rect_contains(s_mem_key[i], col, row)) { mem_press(i); return true; }
    for (int i = 0; i < 4; i++) if (tui_rect_contains(s_mem_act[i], col, row)) { mem_act(i); return true; }
    return true;
}

/* Under the picture: how much of the band, the filter, the AGC, the memories. */
static void mark_key(tui_surface *sf, tui_rect *row);
static void draw_band_keys(tui_surface *sf, tui_rect r, bool filter)
{
    if (ls_tui_is_wide()) {
        tui_rect hole;
        if (ls_tui_cutout(&hole) && r.y < hole.y+hole.h && r.y+r.h > hole.y && hole.x > r.x && hole.x < r.x+r.w)
            r.w = hole.x-r.x-1;
        mark_key(sf, &r);
    }
    const int rx = rx_now();
    char w[16], f[24], a[16], m[16];
    filter_word(rx, w, sizeof(w));
    snprintf(f, sizeof(f), "FILTER %s", w);
    agc_word(rx, a, sizeof(a));
    s_gain_key = filter && s_gain_away && !agc_live(rx);
    if (s_gain_key) {
        char gain[12];
        ls_gain_text(fm_job(),gain,sizeof(gain));
        snprintf(a,sizeof(a),"GAIN %s",gain);
    }
    snprintf(m, sizeof(m), "MEMORY %d", fm_memory_count());
    const char *cap[5] = { "SPAN -", "SPAN +", f, a, m };
    /* A filter that is fixed gives its place to the gain, which can be set. */
    const int part[5] = { 8, 8, filter && !(s_gain_key && filter_why_not(rx)) ? 14 : 0, s_gain_key ? 14 : 10, 11 };
    const uint8_t hue = rx >= 0 ? RX_HUE[rx] : TUI_WHITE;
    int sum = 0, at = 0;
    for (int i = 0; i < 5; i++) sum += part[i];
    for (int i = 0; i < 5; i++) {
        const int x0 = r.x + r.w * at / sum, x1 = r.x + r.w * (at + part[i]) / sum;
        at += part[i];
        if (!part[i]) continue;
        s_band_key[i] = tui_rect_make(x0, r.y, x1 - x0 - 1, r.h);
        const bool live = i == 0 ? fm_band_span_can(-1) : i == 1 ? fm_band_span_can(1)
                        : i == 2 ? !filter_why_not(rx) : i == 3 ? s_gain_key || agc_live(rx) : true;
        rx_key(sf, s_band_key[i], cap[i], i < 2 ? TUI_CYAN : i == 2 ? hue : i == 3 ? s_gain_key ? TUI_MAGENTA : TUI_WHITE : TUI_YELLOW, i == 4 && s_mem_open, live);
    }
}

/* Three cards, or one strip that holds all three. */
static bool step_drawn(int i) { return s_step_value[i].h > 0 || s_levels.name[i].h > 0; }
bool fm_gain_on_page(void) { return step_drawn(1); }
static bool fm_on_page(const ls_opt_t *o)
{
    bool controls = !ls_tui_is_square();      /* the keys above the page */
    if (o->num == o_gain) return fm_gain_on_page();
    if (o->act == o_hf_bands) return controls;
    if (o->act == o_hf_filter) return s_flt_key[1].h > 0 || s_band_key[2].h > 0;
    if (o->get == o_hf_agc) return s_agc_key.h > 0 || (s_band_key[3].h > 0 && !s_gain_key);
    if (o->num != o_squelch) return false;
    if (step_drawn(2)) return true;
    for (int i = 0; controls && i < s_ctl_n; i++) if (s_ctl_id[i] == CTL_SQUELCH) return true;
    return false;
}

static bool band_key_touch(int col, int row)
{
    for (int i = 0; i < 5; i++) {
        if (!tui_rect_contains(s_band_key[i], col, row)) continue;
        if (i < 2) fm_band_span_step(i ? 1 : -1);
        else if (i == 2) open_filter_picker();
        else if (i == 3 && s_gain_key) ls_opt_open(fm_options());
        else if (i == 3) agc_cycle();
        else mem_toggle();
        return true;
    }
    return false;
}

static uint32_t tune_frequency(void) { return FM.freq_hz; }
/* Not EXT_RAM_BSS_ATTR: that section is zeroed at boot and drops the callbacks. */
static ls_radio_tune_t s_tune = {
    .step = tune_step_hz, .frequency = tune_frequency, .cycle = cycle_tune_step,
    .tune = tune_step, .seek = seek_tune,
};

static void draw_quick_controls(tui_surface *sf, tui_rect area)
{
    static const uint8_t HUE[N_STEP] = { TUI_GREEN, TUI_MAGENTA, TUI_CYAN };
    if (s_step_flash_ttl > 0 && --s_step_flash_ttl == 0) s_step_flash = -1;
    memset(s_step_box, 0, sizeof(s_step_box));
    memset(s_levels.name, 0, sizeof(s_levels.name));     /* another shape drew them elsewhere */
    memset(s_step_down, 0, sizeof(s_step_down));
    memset(s_step_up, 0, sizeof(s_step_up));
    memset(s_step_value, 0, sizeof(s_step_value));
    memset(s_step_bar, 0, sizeof(s_step_bar));
    memset(s_tune.keys, 0, sizeof(s_tune.keys));
    rx_strip_forget();
    for (int i = 0; i < 5; i++) s_band_key[i] = tui_rect_make(0, -1, 0, 0);
    if (s_freq_keyboard) { draw_keypad(sf, area); return; }
    if (s_mem_open) { draw_memories(sf, area); return; }
    if (s_band_on && !ls_tui_is_wide() && !ls_tui_compact()) {
        /* The band view has the middle of the page: this is what is under it. */
        const int y = area.y;
        /* The levels first: the keys have the gain when they do not. */
        draw_step_stack(sf, tui_rect_make(area.x, y + 13, area.w, area.h - 13), HUE);
        draw_band_keys(sf, tui_rect_make(area.x, y, area.w, 3), true);
        tui_rect strip=tui_rect_make(area.x,y+3,area.w,7);
        mark_key(sf,&strip);
        ls_radio_tune_draw(&s_tune,sf,strip);
        draw_rx_modes(sf, tui_rect_make(area.x, y + 9, area.w + 1, 3));
        return;
    }
    /* Five-row keys leave three filled rows between their rules. Shorten
       the lower cards' bar travel to pay for the portrait TUNE enclosure. */
    const bool compact = ls_tui_compact();
    if (ls_tui_real_keys()) { draw_step_strip(sf, area, HUE); return; }
    const int tune_h = compact ? 1 : ls_tui_is_wide() ? TUNE_ROWS_WIDE : 7;
    tui_rect tune_r = tui_rect_make(area.x, area.y, area.w, tune_h);
    /* Landscape: MODE and FILTER share TUNE's rows, on its right. TUNE's
       five keys keep a third of the width, which still fits the step. */
    if (!compact && ls_tui_is_wide() && area.w >= 90) {
        tune_r.w = area.w / 3;
        draw_rx_wide(sf, tui_rect_make(area.x + tune_r.w + 1, area.y,
                                       area.w - tune_r.w - 1, tune_h));
    }
    ls_radio_tune_draw(&s_tune, sf, tune_r);
    const int air = compact || ls_tui_is_wide() ? 0 : 1;
    area.y += tune_h + air; area.h -= tune_h + air;
    memset(s_freq_key, 0, sizeof(s_freq_key));
    memset(s_freq_action, 0, sizeof(s_freq_action));
    /* The desk: the strip is a row of its own under TUNE's. */
    if (compact && area.h >= 2) {
        draw_rx_row(sf, tui_rect_make(area.x, area.y, area.w, 1));
        area.y++; area.h--;
    }
    /* Portrait: the strip and the filter under TUNE, while what is left
       still holds the one-line controls; the cards give up the rows. */
    if (!compact && !ls_tui_is_wide() && area.h - RX_STRIP_ROWS >= 9) {
        draw_rx_modes(sf, tui_rect_make(area.x + 1, area.y, area.w - 2, 3));
        draw_rx_filter(sf, tui_rect_make(area.x + 1, area.y + 3, area.w - 2, 3), true);
        area.y += RX_STRIP_ROWS; area.h -= RX_STRIP_ROWS;
    }

    if (ls_tui_is_wide() && !compact) {
        const int h = area.h < ls_levels_rows(area.w) ? area.h : ls_levels_rows(area.w), kw = area.w >= 108 ? 12 : area.w >= 60 ? 8 : 0;
        draw_step_strip(sf, tui_rect_make(area.x, area.y, area.w - (kw ? kw + 1 : 0), h), HUE);
        s_kbd_btn = kw ? tui_rect_make(area.x + area.w - kw, area.y, kw, h) : tui_rect_make(0, -1, 0, 0);
        return;
    }
    if (compact) {
        const int h = 1, y = area.y + (area.h - h) / 2;     /* desk: three one-row sliders */
        for (int i = 0; i < N_STEP; ++i) {
            const int x0 = area.x + area.w * i / N_STEP;
            const int x1 = area.x + area.w * (i + 1) / N_STEP;
            s_step_box[i] = tui_rect_make(x0, y, x1 - x0 - 1, h);
            draw_step_card(sf, s_step_box[i], i, HUE[i]);
        }
        return;
    }

    draw_step_stack(sf, tui_rect_make(area.x + 1, area.y, area.w - 2, area.h), HUE);
}

/* What a column on card i's bar stands for, in its setter's own units. */
static double step_bar_value(int i, tui_rect bar, int col)
{
    const float f = ls_radio_vfo_card_bar_frac(bar, col);
    return i == 0 ? f * 100.0 : i == 1 ? f * 49.6 : f * 100.0;
}

/* The tap's own setters: applied and saved where each one saves. */
static void step_set(int i, double v)
{
    if (i == 0) set_volume(v);
    else if (i == 1) fm_gain_bar(v,true);
    else set_squelch(v);
}

/* A finger still dragging a bar: the speaker and the receiver follow it and
   nothing is saved; step_set saves once when it lets go. Squelch is never
   saved, so its own setter is its preview. */
static void step_preview(int i, double v)
{
    if (i == 0) {
        if (v >= 0 && v <= 100) audio_volume_preview((int)(v + 0.5));
    } else if (i == 1) {
        if (v >= 0 && v <= 49.6) fm_gain_bar(v,false);
    } else set_squelch(v);
}

/* Once a frame, before the deck is laid out again: a finger that went down
   on a card's bar carries it, against the bars the last frame drew. A card
   that went dead under the finger (the mode lost its squelch, the radio its
   gain) is let go without a write, the same no-op its tap is. */
static void step_drag_apply(int ev)
{
    const int i = s_step_drag.bar;
    if (i == 2 && !mode_has_squelch()) return;
    const double v = step_bar_value(i, s_step_drag.rect, s_step_drag.col);
    if (ev == LS_SLIDER_MOVE) step_preview(i, v);
    else step_set(i, v);
}

static void step_follow(void)
{
    const int ev = ls_slider_drag(&s_step_drag, s_step_bar, N_STEP);
    if (ev != LS_SLIDER_IDLE) step_drag_apply(ev);
}

static bool step_touch(int col, int row)
{
    /* The finger that just dragged a bar, coming up within a tap's reach of
       where it went down: the drag already set the value. */
    if (ls_slider_drag_tap_is_lift(&s_step_drag)) return true;
    if (s_mem_open) return mem_touch(col, row);
    if (ls_radio_tune_touch(&s_tune, col, row)) return true;
    if (band_key_touch(col, row)) return true;
    if (rx_touch(col, row)) return true;
    if (ls_levels_pick(&s_levels, col, row)) return true;
    for (int i = 0; i < N_STEP; i++) {
        const tui_rect b = s_step_box[i];
        if (b.h <= 0 || row < b.y || row >= b.y + b.h ||
            col < b.x || col >= b.x + b.w) continue;
        if (i == 2 && !mode_has_squelch()) return true;
        const int part = ls_radio_vfo_card_hit(s_step_down[i], s_step_up[i],
                             s_step_value[i], s_step_bar[i], col, row);
        if (i == 1 && !fm_sdr_gain() && part != LS_RADIO_PART_BAR) {
            if (part == LS_RADIO_PART_UP) fm_step_gain(1);
            if (part == LS_RADIO_PART_DOWN) fm_step_gain(-1);
            if (part == LS_RADIO_PART_VALUE) fm_step_gain(0);
            return true;
        }
        if (part == LS_RADIO_PART_DOWN) {
            ls_quick_t item = QUICK[i + 1]; item.delta = -item.delta;
            ls_quick_fire(&item, ls_quick_grant_builtin());
            s_step_flash = i; s_step_flash_up = false; s_step_flash_ttl = STEP_FLASH_FRAMES;
            return true;
        }
        if (part == LS_RADIO_PART_UP) {
            ls_quick_fire(&QUICK[i + 1], ls_quick_grant_builtin());
            s_step_flash = i; s_step_flash_up = true; s_step_flash_ttl = STEP_FLASH_FRAMES;
            return true;
        }
        if (part == LS_RADIO_PART_BAR) {
            step_set(i, step_bar_value(i, s_step_bar[i], col));
            return true;
        }
        if (part == LS_RADIO_PART_VALUE) {
            if (i == 0) open_volume_entry();
            else if (i == 1) open_gain_entry();
            else open_squelch_entry();
            return true;
        }
    }
    return false;
}

/* Turning to SWEEP starts the sweep, which is what its own idle text always said it did. */

static void show_page(int i)
{
    s_pv.open=false;
    s_freq_keyboard = false;
    s_freq_invalid = false;
    /* A tab that is not on offer does nothing at all. Falling back to VFO
       would stop a running sweep, which is the same reaching-over this
       change exists to remove. */
    if (i == 1 && !pager_mode() && !own_page()) return;
    if (i==3) {s_details=false;ls_wf_source_release();return;}
    s_page = i;
    s_last_mode = (int)FM.mode;
    if (i == 2) {
        /* OPENING THE SPECTRUM DOES NOT START A SWEEP.

           It used to: entering this page took a receiver that was listening
           to something and put it into SCAN, so asking to SEE the signal
           stopped you hearing it. That is the opposite of what a waterfall
           is for, and it is not even the only way in - this page carries a
           RUN button (w) and a MODE button (e) that do exactly this, on
           purpose, when it is wanted.

           So the page now opens on whatever the receiver is already doing:
           the live FFT of the tuned channel while listening, or the sweep
           if a sweep was already running. Starting one is a button press,
           which is where a decision like that belongs. */
    } else {
        ls_wf_source_release();
        s_scope_plot = tui_rect_make(0, -1, 0, 0);
        if (i == 0 && FM.mode == FM_MODE_SCAN) { ls_wf_fm_sweep(false); s_mode_requested = true; }
        /* PAGER no longer reaches over and changes the receiver. A tab is a
           view; picking what the radio does is what MODE is for, and this
           silently putting a listening receiver into POCSAG was one of the
           ways the speaker ended up carrying pager bursts instead of speech.
           The tab only offers itself when a pager mode is already running. */
    }
}

/* Called by the UI task when the control head chooses FM or POCSAG. */
/* Where the VFO deck's parts landed in the last draw (LS_RADIO_PART_*, card
   0 VOLUME, 1 GAIN, 2 SQUELCH), so a test presses or drags the real thing,
   as ls_scr_p25_control_rect does for P25's. */
bool ls_scr_fm_control_rect(int card, int part, int *x, int *y, int *w, int *h)
{
    if (card < 0 || card >= N_STEP) return false;
    const tui_rect r = part == LS_RADIO_PART_UP    ? s_step_up[card]
                     : part == LS_RADIO_PART_VALUE ? s_step_value[card]
                     : part == LS_RADIO_PART_BAR   ? s_step_bar[card]
                                                   : s_step_down[card];
    if (r.h <= 0 || r.w <= 0) return false;
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (w) *w = r.w;
    if (h) *h = r.h;
    return true;
}

void ls_scr_fm_show_page(int page)
{
    if (page >= 0 && page < N_PAGES) {s_details=(page!=3);show_page(page);}
}

static void radio_view(void)
{
    memset(&s_view,0,sizeof(s_view));
    s_view.fm=true;
    s_view.sdr_job_set=true;s_view.sdr_job=(int)fm_job();
    s_view.tone_required=FM.tone_required;
    s_view.frequency=FM.freq_hz;
    s_view.standby=s_standby;
    s_view.mode=FM.mode==FM_MODE_LISTEN?"NFM":fm_mode_label(FM.mode);
    s_view.power=FM.iq_level;
    fm_get_receiver_status(&s_view.receiver);
    {
        const sig_kind_t kind = sig_kind();
    s_view.volume = audio_volume_get();
    s_view.set_volume_pct = panel_set_volume_pct;
    s_view.set_squelch_pct = panel_set_squelch_pct;
    /* Squelch is never saved, so its setter previews it as well. */
    s_view.preview_volume_pct = panel_preview_volume_pct;
    s_view.preview_squelch_pct = panel_set_squelch_pct;
        const carrier_t car = carrier_state(kind);
        s_view.signal = kind == SIG_NONE ? 0.0f : sig_level(kind);
        s_view.gate = (float)lakeshark_fm_squelch_get() * 0.01f;
        s_view.squelch_open = car.open;
        s_view.has_squelch = kind != SIG_NONE && mode_has_squelch();
        s_view.has_signal = kind != SIG_NONE;
        if (!s_view.receiver.receiver_streaming) snprintf(s_view.detail[0], 64, "CARRIER OFFLINE");
        else snprintf(s_view.detail[0], 64, "%s %s", car.key,
                      car.open ? "OPEN" : !strcmp(car.word, "closed") ? "CLOSED" : car.word);
    }
    char sql[12];
    squelch_text(sql, sizeof(sql));
    char gain[16];
    ls_gain_text(fm_job(),gain,sizeof(gain));
    snprintf(s_view.detail[1],64,"SQL %s  GAIN %s",sql,gain);
    snprintf(s_view.detail[2],64,"VOL %d  STEP %.1fk",audio_volume_get(),tune_step_hz()/1000.0);
    LS_SNPRINTF(t_scr_fm_s_more_mode_waterfall, s_view.detail[3],64,"%s / MORE: mode, waterfall, pager",
             lakeshark_fm_frequency_locked() ? "FREQ LOCKED" : "FREQ FREE");
    if (FM.lr_iq_active) {
        snprintf(s_view.detail[1],64,"%s IQ %s / SQL %s", FM.lr_sx ? "SX 1-BIT" : "LR", FM.lr_channel_hz == 12500 ? "12.5k" : "25k", sql);
    }
    if (FM.mode == FM_MODE_LISTEN && FM.tone_show) {
        char tone[20];
        fm_tone_label(FM.tone_detected.selection, tone, sizeof(tone));
        snprintf(s_view.detail[2],64,"TONE %s %c", FM.tone_detected.selection ? tone : "--",
                 ls_motion_pip(FM.tone_detected.selection != 0));
    }
}
static void set_squelch(double value)
{
    if(!(value>=0 && value<=100)) return;
    ls_args_t args={.n=1}; ls_val_t out;
    args.v[0].kind=LS_VAL_FLOAT; args.v[0].f=(float)value;
    ls_action_call("fm.sql",&args,&out,ls_quick_grant_builtin());
}
static void radio_action(char c)
{
    if(c=='M') {s_details=true;return;}
    if(c=='r') {open_radio();return;}
    if(c=='Q') {ls_numpad_open("SQUELCH",squelch_hint(),lakeshark_fm_squelch_get(),set_squelch);return;}
    if(c=='A') {
        scan_engine_stop();
        uint32_t previous=FM.freq_hz;
        ls_args_t args={0}; ls_val_t out;
        args.n=1; args.v[0].kind=LS_VAL_INT; args.v[0].i=s_standby;
        /* Same order as the keypad: the swap is the decision, so release the
           lock, make the move, then hold whichever carrier we landed on. */
        lakeshark_fm_frequency_lock(false);
        if(ls_action_call("fm.freq_hz",&args,&out,ls_quick_grant_builtin())==LS_ACT_OK) {
            s_standby=previous;
            lakeshark_fm_frequency_lock(true);
        }
        return;
    }
    if(c=='['||c==']') {scan_engine_stop();tune_step(c=='['?-1:1);return;}
    if(c=='T') scan_engine_stop();
    if ((c=='u'||c=='U'||c=='j'||c=='J') && !fm_sdr_gain()) {
        fm_step_gain(c=='u'||c=='U' ? 1 : -1);
        return;
    }
    if(c) ls_quick_key(c,QUICK,N_QUICK,ls_quick_grant_builtin(),NULL);
}

static void draw_spectrum_page(tui_surface *sf, tui_rect body)
{
    draw_sweep(sf,body);
}

/* The view tabs as they stand: which pages this mode has, and their names. */
static int build_tabs(ls_btn_t *b)
{
    int nb = 0;
    for (int i = 0; i < N_PAGES; i++) {
        if (i == 1 && !pager_mode() && !own_page()) continue;   /* PAGER decodes or it hides */
        b[nb] = PAGES[i];
        if (i == 1 && own_page()) b[nb].label = own_tab();
        if (i == 1 && FM.mode == FM_MODE_ACARS) b[nb].label = "MESSAGES";
        if (i == 1 && FM.mode == FM_MODE_SAME) b[nb].label = "ALERTS";
        if (i == 1 && FM.mode == FM_MODE_APRS) b[nb].label = "STATIONS";
        if (i == 1 && FM.mode == FM_MODE_AIS) b[nb].label = "VESSELS";
        b[nb].on = s_details ? (i == s_page) : (i == 3);
        s_tab_page[nb] = i;
        nb++;
    }
    return nb;
}

/* ============================================================ SQUARE === */

/* THE VFO ON A SMALL SQUARE GLASS (45 x 26).

   The dial, the level and the live band fill it; tuning is five thumb keys and
   the finger: a tap on the dial types a frequency, a swipe on it moves a step,
   a tap on the band tunes there and a drag carries the band. Band, squelch,
   lock and the rest are on the bottom sheet. */
#define SQ_MODE   10
#define SQ_KEYPAD 11
static ls_sq_key_t s_sq_key[N_PAGES + 1];
static int s_sq_n;

static void draw_square_keys(tui_surface *sf, tui_rect r)
{
    static const uint8_t HUE[] = { TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA };
    ls_btn_t b[N_PAGES];
    s_sq_n = build_tabs(b);
    for (int i = 0; i < s_sq_n; ++i) {
        const int id = s_tab_page[i];
        s_sq_key[i] = (ls_sq_key_t){ id == 3 ? "SCAN" : b[i].label, HUE[id & 3], b[i].on, (int8_t)id, NULL };
    }
    /* Each says how the thing it opens stands. */
    static char dial[16], chans[12];
    snprintf(dial, sizeof(dial), "%.3f", FM.freq_hz / 1e6);
    snprintf(chans, sizeof(chans), "%d ch", scan_channels_count());
    for (int i = 0; i < s_sq_n; ++i) if (s_sq_key[i].id == 1) s_sq_key[i].now = mode_word();
    s_sq_key[0].now = s_spectrum_freq.h ? NULL : dial;
    s_sq_key[s_sq_n - 1].now = scan_engine_active() ? "running" : chans;
    s_sq_key[s_sq_n - 2].now = square_gone() ? "no radio" : s_lora_pager ? "needs SDR" : FM.mode == FM_MODE_SCAN ? "sweep" : "live";
    if (s_page == 0 && s_details) {
        /* You are on the VFO: its key is worth more as the mode, and typing a
           frequency gets one of its own. */
        s_sq_key[0] = (ls_sq_key_t){ "MODE", TUI_GREEN, false, SQ_MODE, mode_word() };
        s_sq_key[s_sq_n++] = (ls_sq_key_t){ "KEYPAD", TUI_BLUE, false, SQ_KEYPAD, "MHz" };
    }
    if (s_sq_n==5) {
        for (int i=0;i<s_sq_n;i++) if (s_sq_key[i].id==2) s_sq_key[i].label="SPECT";
    }
    s_bar = r;
    ls_sq_keys_draw(sf, r, s_sq_key, s_sq_n);
}

static uint32_t vfo_mark(void)
{
    if (!ls_tui_is_square()) return s_band_on ? fm_band_pending() : 0;
    if (!s_scope_span) return 0;
    return hf_on() ? (s_hf_view.mark ? s_hf_view.mark : s_hf_arrow.h ? FM.freq_hz : 0) : ls_wf_pending();
}

static bool confirm_mark(void)
{
    uint32_t hz = vfo_mark();
    if (!hz || hz > 1766000000u || hz < (rx_now() >= 0 ? LS_HF_MIN_HZ : LS_RTL_TUNER_MIN_HZ)) return false;
    if (hz==FM.freq_hz) {
        if (ls_tui_is_square() && !hf_on()) return ls_wf_key(LS_TK_CHAR,'y');
        s_hf_view.offset=0;
        s_hf_view.mark=0;
    } else if (!tune_to(hz)) return false;
    fm_band_confirmed();
    s_glass.dial_hz = hz;
    return true;
}

/* Reserve a separate key alongside the tuning strip, outside the signal. */
static void mark_key(tui_surface *sf, tui_rect *row)
{
    uint32_t hz = vfo_mark();
    if (!hz || row->h < 3) return;
    char value[16];
    snprintf(value, sizeof(value), "%u.%06u", (unsigned)(hz/1000000), (unsigned)(hz%1000000));
    int width = (int)strlen(value) + 2;
    row->w -= width + 1;
    s_mark_key = tui_rect_make(row->x + row->w + 1, row->y, width, row->h);
    if (s_mark_key.y + s_mark_key.h > s_picture_bottom) {
        s_mark_key.y = s_picture_bottom - s_mark_key.h;
        if (ls_tui_is_wide()) s_mark_key.x -= 8; /* clear the TFT camera */
    }
    ls_sq_key(sf, s_mark_key, "TUNE", value, TUI_GREEN, true);
}

/* The scale under the band: its two edges, and between them the width that is
   heard, drawn as wide as it is. */
static void draw_square_scale(tui_surface *sf, tui_rect a, int y, tui_rect plot, uint32_t moving)
{
    char lo[16], hi[16];
    snprintf(lo, sizeof(lo), "%.3f", s_scope_left / 1e6);
    snprintf(hi, sizeof(hi), "%.3f", (s_scope_left + (double)s_scope_span) / 1e6);
    tui_put_str(sf, a, plot.x, y, lo, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    tui_put_str(sf, a, plot.x + plot.w - (int)strlen(hi), y, hi, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    const int rx = rx_now();
    const uint8_t hue = TUI_ATTR((rx >= 0 ? RX_HUE[rx] : TUI_YELLOW) | TUI_BRIGHT, TUI_BLACK);
    if (moving) {
        char to[24];
        snprintf(to, sizeof(to), "> %.4f <", moving / 1e6);
        tui_put_str(sf, a, plot.x + (plot.w - (int)strlen(to)) / 2, y, to, hue);
        return;
    }
    const int at = (int)(((int64_t)FM.freq_hz - s_scope_left) * plot.w / s_scope_span);
    const uint32_t width = rx >= 0 ? fm_rx_filter_hz(rx) : 12500;
    int half = (int)((int64_t)width * plot.w / s_scope_span / 2);
    if (half < 1) half = 1;
    const int l = plot.x + (int)strlen(lo) + 1, r = plot.x + plot.w - (int)strlen(hi) - 2;
    for (int x = -half; x <= half; ++x) {
        const int cx = plot.x + at + x;
        if (cx < l || cx > r) continue;
        tui_put_char(sf, a, cx, y, x == 0 ? '|' : x == -half ? '/' : x == half ? '\\' : '=', hue);
    }
}

static void draw_square(tui_surface *sf, tui_rect a)
{
    memset(s_step_box, 0, sizeof(s_step_box));
    memset(s_levels.name, 0, sizeof(s_levels.name));     /* another shape drew them elsewhere */
    memset(s_tune.keys, 0, sizeof(s_tune.keys));
    rx_strip_forget();
    /* Against the plot the finger went down on: the last frame's. */
    const uint32_t moving = 0;
    s_dial = s_scope_plot = s_pick_key = s_kbd_btn = tui_rect_make(0, -1, 0, 0);
    s_scope_span = 0;

    const uint8_t edge = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t warn = TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK);
    char buf[24];
    const int x0 = a.x + 2, iw = a.w - 4;

    if (s_freq_keyboard) {
        s_quick_rect = tui_rect_make(a.x, a.y + 6, a.w, a.h - 6);
        s_bar = tui_rect_make(0, -1, 0, 0);
        ls_sq_pad_draw(sf, a, FM.freq_hz, s_freq_entry, s_freq_invalid, s_blink, s_freq_key, s_freq_action);
        (void)draw_controls(sf, tui_rect_make(a.x, a.y, a.w, 0), true);
        return;
    }

    const int keys_y = a.y + a.h - LS_SQ_KEY_H, tune_y = keys_y - LS_SQ_KEY_H;
    const char *receiver = s_lora_pager ? NULL : receiver_text();
    const ls_rsel_sdr_state_t sdr = ls_rsel_sdr_missing(fm_job());
    const bool gone = sdr == LS_RSEL_SDR_NONE || sdr == LS_RSEL_SDR_GONE;
    const sig_kind_t kind = sig_kind();
    const carrier_t car = carrier_state(kind);

    /* The glass: figures, what the receiver hears, the level and its gate. */
    const tui_rect g = tui_rect_make(a.x, a.y, a.w, 9);
    ls_radio_bezel(sf, g, NULL);
    lcd_rail(sf, g, x0, a.y, iw);
    if (receiver || kind != s_sig_kind) s_glass.hold = 0.0f;
    s_sig_kind = kind;
    ls_radio_glass_sample(&s_glass, gone || receiver || kind == SIG_NONE ? 0.0f : sig_level(kind));
    s_dial = tui_rect_make(a.x, a.y, a.w, 7);
    int y = ls_radio_glass_figures(&s_glass, sf, g, a.y + 1, moving ? moving : FM.freq_hz, NULL, s_blink, false, false);
    ls_radio_glass_wipe(&s_glass, sf, g, a.y + 1, y, (int)FM.mode);
    if (gone || receiver) {
        tui_put_str(sf, g, x0, y, gone && FM.freq_hz < FM_LR_MIN_HZ &&
                    ls_lora_chip() == LS_LORA_CHIP_LR20XX ? ls_tr("LR2021 min 85 MHz") :
                    sdr == LS_RSEL_SDR_GONE ? ls_tr("RTL-SDR DROPPED OFF") :
                    gone ? ls_tr("NO RTL-SDR") : ls_tr(receiver), warn);
    } else if (hf_on()) {
        step_value(2, buf, sizeof(buf));
        const int x = kv(sf, g, x0, y, "SQL", buf, car.open ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : edge);
        (void)draw_hf_line(sf, g, x, y, x0 + iw - x);
    } else {
        if (mode_has_squelch()) step_value(2, buf, sizeof(buf));
        int x = kv(sf, g, x0, y, mode_has_squelch() ? "SQL" : car.key,
                   mode_has_squelch() ? buf : car.word,
                   car.lit ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
        const int x1 = draw_extra(sf, g, x, y, false);
        if (FM.lr_iq_active && FM.lr_gaps) snprintf(buf, sizeof(buf), "%lu gaps", (unsigned long)FM.lr_gaps);
        else snprintf(buf, sizeof(buf), "%u.%04u", (unsigned)(s_standby / 1000000u), (unsigned)((s_standby % 1000000u) / 100u));
        const int bx = x0 + iw - (int)strlen(buf) - 2;
        if (bx > x1) {
            if (!FM.lr_iq_active || !FM.lr_gaps) tui_put_str(sf, g, bx, y, "B", edge);
            tui_put_str(sf, g, bx + 2, y, buf, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
    }
    ls_radio_glass_meter(&s_glass, sf, g, x0, y + 1, iw, 1, kind == SIG_NONE ? 0.0f : sig_level(kind),
                         kind != SIG_NONE && !gone, car.open, mode_has_squelch(), sig_gate(kind), "SQL");

    /* The band, live. */
    const int top = a.y + g.h, scale_y = tune_y - 1;
    bool have = false;
    if (hf_on() && !gone && !receiver) {
        have = true;
        s_scope_plot = tui_rect_make(a.x + 1, top, a.w - 2, scale_y - top + 1);
        tui_rect hit = s_scope_plot;
        if (hit.y + hit.h > s_picture_bottom) hit.h = s_picture_bottom - hit.y;
        int zoom = scope_follow(&s_hf_view, hit, FM.freq_hz, 2*hf_scope_half()/s_hf_div, 1766000000);
        if (zoom > 0 && s_hf_div < 8) s_hf_div *= 2;
        if (zoom < 0 && s_hf_div > 1) s_hf_div /= 2;
        fm_pan_request(FM.freq_hz,s_hf_view.offset,s_hf_view.dragging);
        draw_hf_scope(sf, a, a.x + 1, top, a.w - 2, scale_y - top + 1);
        s_scope_span = 2 * hf_scope_half()/s_hf_div;
        uint32_t center = FM.freq_hz + s_hf_view.offset;
        s_scope_left = center - s_scope_span/2;
        s_hf_arrow=scope_arrow(sf,s_scope_plot,FM.freq_hz,center,s_scope_span,
                               !fm_in_band(-(int64_t)s_hf_view.offset,FM_RTL_RATE));
        scope_lines(sf, s_scope_plot, FM.freq_hz,center,s_scope_span,
                    scope_col(s_hf_view.mark, center, s_scope_span, s_scope_plot.w));
    } else {
        ls_wf_source_select(LS_WF_SRC_FM);
        ls_wf_source_pump();
        have = !gone && !ls_wf_idle_reason();
        const int bottom = scale_y;
        if (have) {
            ls_sq_band_keep();
            const tui_rect band = tui_rect_make(a.x, top, a.w, bottom - top);
            ls_wf_scope(FM.freq_hz, tune_step_hz(), s_picture_bottom);
            ls_wf_draw_mini(sf, band);
            s_scope_plot = tui_rect_make(band.x + 1, band.y, band.w - 2, band.h);
            if (ls_wf_window(&s_scope_left, &s_scope_span)) draw_square_scale(sf, a, bottom, s_scope_plot, moving);
        }
    }
    if (gone) {
        /* The band as it was, dim and dated; then the key that fixes it. */
        const bool had = ls_sq_band_last(sf, tui_rect_make(a.x, top, a.w, scale_y - top - 4));
        s_pick_key = tui_rect_make(a.x + 1, had ? scale_y - 4 : top + 1, a.w - 2, had ? 5 : scale_y - top - 1);
        ls_sq_key(sf, s_pick_key, "PICK RADIO", square_need(), TUI_GREEN, true);
    } else if (!have) tui_put_str(sf, a, x0, top + 1, ls_tr(receiver ? receiver : "waiting for the band"), LS_ATTR_DIM);

    s_quick_rect = tui_rect_make(a.x, tune_y, a.w, LS_SQ_KEY_H);
    mark_key(sf, &s_quick_rect);
    ls_sq_tune_draw(&s_tune, sf, s_quick_rect);
    draw_square_keys(sf, tui_rect_make(a.x, keys_y, a.w, LS_SQ_KEY_H));
    (void)draw_controls(sf, tui_rect_make(a.x, a.y, a.w, 0), true);
}

/* A tap on what only the square glass has. */
static bool square_touch(int col, int row)
{
    if (tui_rect_contains(s_bar, col, row)) {
        const int id = ls_sq_keys_hit(s_bar, s_sq_key, s_sq_n, col, row);
        if (id == SQ_MODE) open_mode_picker();
        else if (id == SQ_KEYPAD) toggle_freq_keyboard();
        else if (id >= 0) show_page(id);
        return true;
    }
    if (!s_freq_keyboard && tui_rect_contains(s_pick_key, col, row)) { open_radio(); return true; }
    if (s_page != 0 || s_freq_keyboard) return false;
    if (tui_rect_contains(s_dial, col, row)) { toggle_freq_keyboard(); return true; }
    if (s_scope_span && tui_rect_contains(s_scope_plot, col, row)) {
        if (!hf_on()) return ls_wf_touch(col, row);
        if (scope_return(&s_hf_view,s_hf_arrow,col,row)) return true;
        s_hf_view.mark = scope_pick(s_scope_left+s_scope_span/2, s_scope_span, s_scope_plot.w,
                                    col-s_scope_plot.x, FM.freq_hz, tune_step_hz());
        return true;
    }
    return false;
}

/* Sideways: on the band the band goes with the finger, on the dial one step,
   left for up. On the full spectrum page the same drag tunes; on a decoder's
   page it does what its own list does. */
static bool swipe(int dx, int dy, int col, int row)
{
    if (!ls_tui_is_square()) return false;
    (void)dy;
    if (s_live_face || (tray.enabled && row>=tray.top)) return true;
    if (ls_calls_active()) return ls_calls_swipe(dx);
    if (!dx || !s_details || s_freq_keyboard || ls_here_up(&HERE)) return false;
    if (ls_tui_is_square() && s_page == 0 && tui_rect_contains(s_dial, col, row)) return tune_step(dx < 0 ? 1 : -1);
    if (s_page == 0 || s_page == 2) return true;
    if (s_page == 1 && FM.mode == FM_MODE_AIS) return fm_ais_swipe(dx);
    if (s_page == 1 && FM.mode == FM_MODE_APRS) return fm_aprs_swipe(dx);
    if (s_page == 1 && FM.mode == FM_MODE_SAME) return fm_same_swipe(dx);
    if (s_page == 1 && s_pv.open) {
        rx_pages_refind(&s_pv, &FM_PAGES);
        const bool used = rx_pages_swipe(&s_pv, &FM_PAGES, dx);
        rx_pages_remember(&s_pv, &FM_PAGES);
        return used;
    }
    return false;
}

/* Upper case action ids belong to the receiver. Lower case ids are the
   waterfall's own keys, even where the app reuses their keyboard letters. */
void ls_rf_receiver(ls_rf_panel_t *p, bool falls)
{
    const bool square=ls_tui_is_square();
#if defined(ESP_PLATFORM) && !defined(CONFIG_LS_BOARD_T_DISPLAY_P4)
    const bool ordered=false;
#else
    const bool ordered=!falls && !square;
#endif
    char step[16], value[20];
    tune_step_label(step,sizeof(step));
    if (!s_lora_pager) ls_rf_gain(p,fm_job());
    else {
        ls_rf_add(p,'A',"RADIO","AGC AUTO",TUI_CYAN,false,false);
        ls_rf_add(p,'E',"MODE",mode_word(),TUI_CYAN,false,false);
        ls_rf_add(p,'O',"OPTIONS","PAGER",TUI_WHITE,false,false);
        return;
    }
    if (!falls && !p->has_gain) {
        const int count=p->count;
        ls_rf_add(p,'G',"GAIN","fixed",TUI_WHITE,false,true);
        ls_rf_key_t fixed=p->keys[count];
        fixed.dim=true;
        if (count) p->keys[1]=p->keys[0];
        else ls_rf_add(p,'A',"RADIO",ls_rsel_button(fm_job()).value,TUI_CYAN,false,false);
        p->keys[0]=fixed;
    }
    /* Leave the first two slots to GAIN. Its companion follows LOCK so the
       three levels occupy six slots before both pairs of tuning keys. */
    ls_rf_key_t gain_action={0};
    if (ordered && p->count==2) gain_action=p->keys[--p->count];
    const int seek=scan_engine_seek_direction(), rx=rx_now();
    if (!falls || mode_has_squelch()) {
        const bool squelch=mode_has_squelch();
        step_value(2,value,sizeof(value));
        ls_rf_add(p,'Q',"SQUELCH",squelch?value:"unavailable",TUI_CYAN,false,true);
        p->keys[p->count-1].dim=!squelch;
    }
    step_value(0,value,sizeof(value));
    ls_rf_add(p,'V',"VOLUME",value,TUI_GREEN,false,true);
    const int levels=p->count;
    if (!ls_tui_real_keys() || square) {
        ls_rf_add(p,'<',"DOWN",step,TUI_BLUE,false,false);
        ls_rf_add(p,'>',"UP",step,TUI_BLUE,false,false);
        if (ordered) {
            ls_rf_add(p,'L',"SEEK DOWN",seek<0?"stop":"",TUI_GREEN,seek<0,false);
            ls_rf_add(p,'R',"SEEK UP",seek>0?"stop":"",TUI_GREEN,seek>0,false);
        }
        ls_rf_add(p,'T',"STEP",step,TUI_BLUE,false,false);
        ls_rf_add(p,'D',"KEYPAD","MHz",TUI_BLUE,false,false);
        if (!ordered) {
            ls_rf_add(p,'L',"SEEK <",seek<0?"stop":"down",TUI_GREEN,seek<0,false);
            ls_rf_add(p,'R',"SEEK >",seek>0?"stop":"up",TUI_GREEN,seek>0,false);
        }
    }
    if (ordered) ls_rf_add(p,'E',"MODE",mode_word(),TUI_CYAN,false,false);
    if (!falls) {
        ls_rf_add(p,'S',"SAVE","FREQS",TUI_YELLOW,false,false);
        ls_rf_add(p,'K',"LOCK",lakeshark_fm_frequency_locked()?"ON":"off",TUI_BLUE,lakeshark_fm_frequency_locked(),false);
    }
    if (ordered && gain_action.id) p->keys[p->count++]=gain_action;
    if (!ordered) ls_rf_add(p,'E',"MODE",mode_word(),TUI_CYAN,false,false);
    const char *band=hf_on()?hf_band_word():ls_wf_preset_current(LS_WF_SRC_FM);
    snprintf(value,sizeof(value),"%s",band);
    char *freq=strchr(value,' ');
    if (freq && strlen(value)>9) *freq=0;
    ls_rf_add(p,'N',"BAND",value,TUI_CYAN,false,false);
    if (rx>=0 && !filter_why_not(rx)) {
        filter_word(rx,value,sizeof(value));
        ls_rf_add(p,'F',"FILTER",value,TUI_CYAN,false,false);
    }
    if (agc_live(rx)) ls_rf_add(p,'J',"AGC",fm_hf_agc_label(fm_hf_get()->agc),TUI_MAGENTA,false,false);
    if (falls) {
        ls_rf_add(p,'B',"MUTE",audio_is_muted()?"ON":"off",TUI_YELLOW,audio_is_muted(),false);
        return;
    }
    ls_rf_add(p,'A',"RADIO",ls_rsel_button(fm_job()).value,TUI_CYAN,false,false);
    const int look=p->count;
    if (s_page==0 && !square) {
        snprintf(value,sizeof(value),"%uk",(unsigned)(fm_band_span()/1000));
        ls_rf_add(p,'Z',"ZOOM",value,TUI_BLUE,false,false);
        ls_rf_band_display(p);
    } else ls_rf_display(p);
    ls_rf_add(p,'B',"MUTE",audio_is_muted()?"ON":"off",TUI_YELLOW,audio_is_muted(),false);
    if (s_page==0 && !square) ls_rf_add(p,'Y',"MEMORY","slots",TUI_YELLOW,false,false);
    if (ls_opt_count(fm_options())) ls_rf_add(p,'O',"OPTIONS",mode_word(),TUI_WHITE,false,false);
    ls_rf_add(p,'1',"VFO",mode_word(),TUI_BLUE,s_page==0,false);
    if (pager_mode() || own_page()) ls_rf_add(p,'2',own_page()?own_tab():"PAGES",mode_word(),TUI_YELLOW,false,false);
    ls_rf_add(p,'3',"SPECTRUM",ls_wf_cfg()->paused?"held":"live",TUI_MAGENTA,s_page==2,false);
    ls_rf_add(p,'4',"SCAN",scan_engine_active()?"running":"channels",TUI_GREEN,scan_engine_active(),false);
    ls_rf_add(p,'5',"CALLS","archive",TUI_YELLOW,false,false);
    ls_rf_add(p,'7',"HERE",ls_here_count(&HERE),TUI_CYAN,false,false);
    ls_rf_add(p,'W',"SWEEP",FM.mode==FM_MODE_SCAN?"stop":"start",TUI_GREEN,FM.mode==FM_MODE_SCAN,false);

    if (!square) return;
    const int cols=p->grid.cols, capacity=cols*p->grid.rows;
    int slot=0;
    for (int i=0;i<levels;i++) {
        ls_rf_key_t *k=&p->keys[i];
        if (i==0) k->span=3;
        if (k->id=='Q') slot=cols;
        k->slot=slot;
        slot+=k->span;
    }
    slot=capacity;
    for (int i=levels;i<p->count;i++) {
        const int row=(slot+cols-1)/cols*cols;
        if (i==look && row+p->count-i<=capacity*5) slot=row;
        p->keys[i].slot=slot++;
    }
    p->positioned=true;
}

void ls_rf_adjust(char id,int dir)
{
    switch (id) {
    case '<': case '>': tune_step(id=='<'?-1:1); break;
    case 'T': cycle_tune_step(); break;
    case 'D': show_page(0); toggle_freq_keyboard(); break;
    case 'L': case 'R': seek_tune(id=='L'?-1:1); break;
    case 'E': open_mode_picker(); break;
    case 'N': if (hf_on()) open_hf_band_picker(); else open_band_picker(); break;
    case 'A': open_radio(); break;
    case 'S': o_freqs_save(NULL); break;
    case 'K': toggle_frequency_lock(); break;
    case 'B': audio_toggle_mute(); break;
    case 'W': toggle_sweep(); break;
    case 'F': filter_cycle(); break;
    case 'J': agc_cycle(); break;
    case 'Z':
        if (fm_band_span_can(-1)) fm_band_span_step(-1);
        else while (fm_band_span_can(1)) fm_band_span_step(1);
        break;
    case 'Y': mem_toggle(); break;
    case 'O': ls_opt_open(fm_options()); break;
    case '5': ls_calls_open("FM"); ls_wf_source_release(); break;
    case '7': here_open(); break;
    case '1': case '2': case '3': case '4':
        tray.open=false;
        show_page(id-'1');
        break;
    case 'V': case 'G': case 'Q':
        if (dir) {
            ls_quick_t q=QUICK[id=='V'?1:id=='G'?2:3];
            q.delta*=dir;
            ls_quick_fire(&q,ls_quick_grant_builtin());
        } else if (id=='V') open_volume_entry();
        else if (id=='G') open_gain_entry();
        else open_squelch_entry();
        break;
    default: ls_wf_key(LS_TK_CHAR,id); break;
    }
}

static void draw_page(tui_surface *sf, tui_rect area);
extern const ls_tui_screen_t ls_scr_fm;
extern bool cell_monitor_receiver_closing(void) __attribute__((weak));

static void draw_body(tui_surface *sf, tui_rect area)
{
    if (cell_monitor_receiver_closing && cell_monitor_receiver_closing()) {
        ls_panel_box(sf,area,"RECEIVER",TUI_YELLOW);
        ls_safe_line(sf,area,area.y+2,"Receiver closing",TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        return;
    }
    /* Every frame, whatever is shown, so a drag always sees its finger lift;
       then the bars are forgotten until the deck draws them again, so a
       page without the deck has none for a finger to take. */
    const bool picture = !s_freq_keyboard &&
                         !s_mem_open && !ls_here_up(&HERE) && !ls_calls_active() && !square_gone();
    const bool square=ls_tui_is_square();
    if (square && ls_tui_screen_now()==&ls_scr_fm) {
        static char title[40];
        const char *name=NULL;
        if (picture && !s_lora_pager) {
            snprintf(title,sizeof(title),"%s / %s",ls_tr("RECEIVER"),ls_rsel_name(ls_rsel_effective(fm_job())));
            name=title;
        }
        ls_tui_screen_title(name);
    }
    const int limit=square || ls_tui_is_wide() ? 10 : 19;
    ls_rf_begin(&tray,area,picture,limit);
    tui_rect hole;
    if (tray.enabled && ls_tui_cutout(&hole) && !ls_tui_is_wide() && hole.y+hole.h>area.y) {
        area.h-=hole.y+hole.h-area.y;
        area.y=hole.y+hole.h;
    }
    if (tray.enabled) area.h--;
    s_picture_bottom = tray.boundary;
    if (!tray.depth && !tray.moving) step_follow();
    else if (ls_slider_drag_drop(&s_step_drag)) step_drag_apply(LS_SLIDER_DONE);
    const bool frozen = tray.enabled && !ls_picker_active() &&
        ls_tui_tray_freeze(sf, area, &tray, tray.moving || tray.settling);
    if (!frozen) {
        s_pick_key = tui_rect_make(0, -1, 0, 0);
        s_free = tui_rect_make(0, 0, 0, 0);
        s_live_face = false;
        s_spectrum_freq.h = s_mark_key.h = 0;
        memset(s_step_bar, 0, sizeof(s_step_bar));
        static int seen = -2;
        const int rx = rx_now();
        if (rx != seen) { seen = rx; fm_band_span_for(rx); }
        const fm_band_rx_t b = band_rx();
        band_act(fm_band_follow(&b));
        const sig_kind_t kind = sig_kind();
        fm_band_level(kind == SIG_NONE ? 0.0f : sig_level(kind), kind != SIG_NONE);
        const bool had_band = s_band_on;
        s_band_on = s_band_beside = false;
        draw_page(sf, area);
        if (had_band && !s_band_on) fm_band_release();
        ls_tui_tray_save();
    }
    if (tray.enabled) {
        const int64_t at = esp_timer_get_time();
        if (tray.depth) {
            if (s_details) ls_rf_receiver(&tray,false);
            else {
                char value[16];
                ls_rf_gain(&tray,fm_job());
                step_value(2,value,sizeof(value));
                if (mode_has_squelch()) ls_rf_add(&tray,'Q',"SQUELCH",value,TUI_CYAN,false,true);
                step_value(0,value,sizeof(value));
                ls_rf_add(&tray,'V',"VOLUME",value,TUI_GREEN,false,true);
                ls_rf_add(&tray,'A',"RADIO",ls_rsel_button(fm_job()).value,TUI_CYAN,false,false);
                ls_rf_add(&tray,'O',"OPTIONS",mode_word(),TUI_WHITE,false,false);
                ls_rf_add(&tray,'5',"CALLS","archive",TUI_YELLOW,false,false);
                ls_rf_add(&tray,'7',"HERE",ls_here_count(&HERE),TUI_CYAN,false,false);
            }
        }
        area.h++;
        ls_rf_draw(&tray,sf,area,ls_rf_adjust);
        ls_tui_tray_note(esp_timer_get_time() - at);
    }
}

/* Sideways: the levels, and TUNE with MODE over them where no key does it. */
static int wide_deck_rows(int w) { return ls_levels_rows(w) + (ls_tui_real_keys() ? 0 : TUNE_ROWS_WIDE); }

/* The VFO page around the band view, in each shape it is held in. False where
   the page is too small for one: the older layout takes it. */
static bool band_layout(tui_rect *body, tui_rect *band, tui_rect *keys, bool compact, bool square, bool wide, bool pad)
{
    const tui_rect b = *body;
    if (square) {
        if (b.h < 22) return false;
        const int glass = 8, deck = pad ? b.h - glass : 7;
        *body = tui_rect_make(b.x, b.y, b.w, glass);
        s_quick_rect = tui_rect_make(b.x, b.y + b.h - deck, b.w, deck);
        if (pad) return true;
        *band = tui_rect_make(b.x, b.y + glass, b.w, b.h - glass - deck);
    } else if (compact) {
        return false;
    } else if (wide) {
        const int deck = pad ? 13 : wide_deck_rows(b.w), top = b.h - deck;
        if (top < (pad ? 7 : 11) || b.w < 90) return false;
        const int gw = b.w * 2 / 5;
        s_band_beside = true;
        *body = tui_rect_make(b.x, b.y, gw, top);
        *band = tui_rect_make(b.x + gw + 1, b.y, b.w - gw - 1, top - 4);
        *keys = tui_rect_make(b.x + gw + 1, b.y + top - 4, b.w - gw - 1, 4);
        s_quick_rect = tui_rect_make(b.x, b.y + top, b.w, deck);
    } else {
        /* Under the picture: its keys, TUNE, the modes, a free row and as many
           levels as stand a fingertip apart and leave the picture eight rows. */
        const int glass = 13, room = b.h - glass - 13 - 8;
        int h, gap;
        const int n = ls_level_stack(room, N_STEP, 6, &h, &gap);
        const int deck = pad ? 26 : 13 + n * h + (n > 1 ? (n - 1) * gap : 0);
        if (!pad && !n) return false;
        if (b.h - glass - deck < (pad ? 0 : 8)) return false;
        *body = tui_rect_make(b.x, b.y, b.w, glass);
        *band = tui_rect_make(b.x, b.y + glass, b.w, b.h - glass - deck);
        s_quick_rect = tui_rect_make(b.x, b.y + b.h - deck, b.w, deck);
    }
    s_band_on = band->h >= 6;
    return true;
}

static void draw_page(tui_surface *sf, tui_rect area)
{
    ls_rsel_fm_context(FM.freq_hz, lora_carries());
    if (ls_here_up(&HERE)) {
        LS_SNPUTS(t_scr_fm_here_hint, s_hint, sizeof(s_hint), "UP/DOWN move  ENTER open/tune  G GPS  P packs  ESC back");
        ls_here_draw(sf, area);
        return;
    }
    if (ls_calls_active()) {
        LS_SNPUTS(t_scr_fm_up_down_calls_p, s_hint, sizeof(s_hint), "UP/DOWN calls  P play  S stop  D delete  O options  ESC back");
        ls_wf_source_release(); ls_calls_draw(sf, area); return;
    }
    lora_pager_sync();
    snprintf(s_hint,sizeof(s_hint),"%s%s",s_details?
             (ls_tui_is_wide() && s_page == 2 ?
              "LEFT/RIGHT select  SPACE tune  E mode  T freq  K lock  R radio  0 scanner" :
              ls_tui_is_wide() && s_page == 0 ?
              "LEFT/RIGHT step  ,/. seek  / step size  T freq  0 scanner" :
              "E mode  T tune  K lock  N band  W sweep  R radio  0 scanner"):
             "LEFT/RIGHT tune  UP/DOWN controls  M details  R radio",
             ls_opt_count(fm_options()) ? "  O options" : "");
    if (s_details && s_page == 0) LS_SNPUTS(t_scr_fm_left_right_step_seek, s_hint, sizeof(s_hint), "LEFT/RIGHT step  D mode  F filter  / STEP  ,/. seek");
    if (s_details && s_page == 0 && scan_engine_active())
        LS_SNPUTS(t_scr_fm_n_next_k_skip, s_hint, sizeof(s_hint), "N next K skip H hold/resume X stop ,/. seek / STEP");
    if (ls_rsel_saved(LS_RSEL_FM) == LS_RSEL_LORA && ls_lora_chip() == LS_LORA_CHIP_LR20XX &&
        (FM.freq_hz < FM_LR_MIN_HZ || FM.freq_hz > LS_LORA_RX_EXT_MAX_HZ))
        LS_SNPUTS(t_scr_fm_lr2021_85_2740_mhz, s_hint, sizeof(s_hint), "LR2021 85-2740 MHz, below 85 MHz needs an SDR");
    if (!s_details && ls_tui_compact() && area.h >= 12) {
        /* Desk: the scanner keeps the window's toolbar and view tabs. */
        radio_view();
        (void)draw_controls(sf, tui_rect_make(area.x, area.y, area.w, 1), true);
        ls_btn_t b[N_PAGES];
        const int nb = build_tabs(b);
        s_tab_count = nb;
        s_bar = tui_rect_make(area.x, area.y + 1, area.w, 1);
        ls_btn_tabs_flat_slot(sf, s_bar, b, nb, -1, LS_BTN_SLOT_QUICK);
        ls_radio_panel_draw(&s_radio, &s_view, sf,
                            tui_rect_make(area.x, area.y + 2, area.w, area.h - 2));
        return;
    }
    if (!s_details && ls_tui_is_square()) {
        draw_square_keys(sf, tui_rect_make(area.x, area.y + area.h - LS_SQ_KEY_H, area.w, LS_SQ_KEY_H));
        (void)draw_controls(sf, tui_rect_make(area.x, area.y, area.w, 0), false);
        area.h -= LS_SQ_KEY_H;
    }
    if (!s_details) { radio_view(); ls_radio_panel_draw(&s_radio,&s_view,sf,area); return; }
    s_blink++;
    if (s_last_mode != (int)FM.mode) {
        s_last_mode = (int)FM.mode;
        /* Ours, arriving late: honour the page the user picked. Anyone
           else's - console, Flipper, the control head - still moves it. */
        if (s_mode_requested) s_mode_requested = false;
        else s_page = mode_page(FM.mode);
    }
    if (ls_tui_is_square() && (s_page==0 || s_page==2) && tray.enabled && !square_gone() && !s_lora_pager) {
        s_bar.h = s_quick_rect.h = s_controls.h = s_kbd_btn.h = s_lcd_rect.h = s_dial.h = 0;
        s_scope_span = 0;
        s_falls.bar.h = 0;
        s_pick_key.h=0;
        int bottom=area.y+area.h-2*LS_SQ_KEY_H;
        draw_sweep(sf,tui_rect_make(area.x,area.y,area.w,bottom-area.y));
        s_mark_key=s_falls.bar;
        tui_rect row=tui_rect_make(area.x,bottom,area.w,LS_SQ_KEY_H);
        if (s_page==0) {
            s_quick_rect=row;
            ls_sq_tune_draw(&s_tune,sf,row);
        } else ls_sq_scope_keys(&s_falls,sf,row,NULL,0);
        row.y+=LS_SQ_KEY_H;
        draw_square_keys(sf,row);
        return;
    }
    if (ls_tui_is_square() && s_page == 0) { draw_square(sf, area); return; }
    area=ls_key_clear_camera(area);
    /* The desk lays out as landscape does, at one row a bar. */
    const bool compact = ls_tui_compact();
    const bool square = ls_tui_is_square();
    const bool wide = (ls_tui_is_wide() && !square) || compact;
    /* Three rows in portrait: a two row bar with one line of text has no middle row to put it on. */

    const bool top_tabs = compact || (wide && ls_tui_keyboard_mode());
    const int bar_h = compact ? 1 : square ? LS_SQ_KEY_H : wide ? (top_tabs ? 3 : 4) : 5;
    const int bar_pad = 0;
    tui_rect body;
    if (top_tabs) {
        s_bar = tui_rect_make(area.x, area.y, area.w, bar_h);
        body = tui_rect_make(area.x, area.y + bar_h, area.w, area.h - bar_h);
    } else {
        s_bar = tui_rect_make(area.x, area.y + area.h - bar_h - bar_pad,
                              area.w, bar_h);
        body = tui_rect_make(area.x, area.y, area.w,
                             area.h - bar_h - bar_pad);
    }


    if (body.h <= 0) return;
    /* Landscape keeps the compact bar even without a keyboard: the VFO
       page's waterfall is only a few rows tall there already. */
    const bool vfo = s_page == 0;
    /* A saved slide preference may move shortcuts to the sheet, but
       the receiver's own controls stay beside its live picture. */
    int control_rows = square ? ls_btn_raised_height(body, ctl_count(vfo))
                              : ls_btn_raised_height_shown(body, ctl_count(vfo));
    /* Portrait uses two compact rows on both receiver pages. The spectrum
       keeps volume/squelch here while the VFO groups its quick controls below. */
    if (!wide && body.h >= 40 && control_rows) control_rows = 8;
    if (wide && control_rows > 3) control_rows = 3;
    if (wide && s_freq_keyboard && body.h<22) control_rows=0;
    if (wide && !top_tabs && control_rows && body.h>=22) control_rows=4;
    /* Desk: the view tabs and the controls share one toolbar row when the
       window is wide enough for both, else the controls take the next. */
    tui_rect ctl_rect = tui_rect_make(area.x, top_tabs ? area.y + bar_h : area.y, area.w, control_rows);
    if (compact) {
        /* Desk: the controls are the one toolbar under the menu bar; the
           view tabs are a tab strip on the body's top edge under it. */
        control_rows = 1;
        ctl_rect = tui_rect_make(area.x, area.y, area.w, 1);
        s_bar = tui_rect_make(area.x, area.y + 1, area.w, 1);
        if (ls_dui_desk() && area.w >= 40) {
            /* A desk window: the tab strip and the body a cell off the frame. */
            s_bar = tui_rect_make(area.x + 1, area.y + 1, area.w - 2, 1);
            body.x++; body.w -= 2;
        }
    }
    body.y += control_rows;
    body.h -= control_rows;
    tui_rect lens;
    if (wide && !top_tabs && ls_tui_cutout(&lens) &&
        s_bar.y < lens.y+lens.h && s_bar.y+bar_h > lens.y) {
        s_bar.y=body.y;
        body.y+=bar_h;
    }

    /* THE SPLIT.

       The VFO page is glass over a deck, and the two share the body. The
       glass wants enough rows for the block figures, a line of readouts and
       the meter; the deck wants enough for three cards or for the keypad,
       and the keypad asks for more, so entering a frequency hands it rows
       the glass can spare. Below the point where both fit, the glass takes
       the pane and the controls stay on the bar above - which is the only
       posture where nothing is lost by it. */
    memset(s_step_box, 0, sizeof(s_step_box));
    memset(s_step_value, 0, sizeof(s_step_value));
    memset(s_levels.name, 0, sizeof(s_levels.name));     /* another shape drew them elsewhere */
    rx_strip_forget();
    for (int i = 0; i < 5; i++) s_band_key[i] = tui_rect_make(0, -1, 0, 0);
    s_kbd_btn = tui_rect_make(0, -1, 0, 0);
    tui_rect deck_frame = tui_rect_make(0, -1, 0, 0);
    tui_rect band_r = tui_rect_make(0, -1, 0, 0), band_keys = band_r;
    s_lcd_rect = band_r;
    const bool pad = s_freq_keyboard || s_mem_open;
    if (vfo && band_layout(&body, &band_r, &band_keys, compact, square, wide, pad)) {
        /* laid out around the band view */
    } else if (vfo) {
        /* Short landscape panes still need the deck: seven glass rows
           suffice when the meter stays in the frequency column. */
        const int lcd_min  = compact ? 5 : wide ? 7 : 12;
        /* Desk: a tune row, the mode strip and a slider row, or the
           frequency field. */
        const int deck_min = compact ? 5 : !wide ? 23 : pad ? 11 : wide_deck_rows(body.w);   /* desk: three rows in a group box */
        int lcd_h = compact ? body.h - deck_min
                  : wide ? (body.h < 19 ? 7 : 8)
                         : (s_freq_keyboard ? 14 : body.h * 7 / 20);
        /* Landscape: the glass has every row the deck does not need. */
        if (wide && !compact && !pad)
            lcd_h = body.h >= lcd_min + deck_min ? body.h - deck_min : body.h;
        if (!wide && lcd_h > 24) lcd_h = 24;
        if (lcd_h > body.h) lcd_h = body.h;
        if (body.h - lcd_h < deck_min) {
            lcd_h = body.h >= lcd_min + deck_min ? body.h - deck_min : body.h;
        }
        if (body.h - lcd_h >= deck_min) {
            s_quick_rect = tui_rect_make(body.x, body.y + lcd_h,
                                         body.w, body.h - lcd_h);
            body.h = lcd_h;
            /* Landscape's view tabs sit at the top (see below); its deck is
               the actual bottom of the screen, so the toggle's corner comes
               out of the deck instead of the tab strip. */
            if (compact) {
                /* The deck sits in an etched group box on the face. */
                deck_frame = s_quick_rect;
                s_quick_rect = tui_rect_make(deck_frame.x + 1, deck_frame.y + 1,
                                             deck_frame.w - 2, deck_frame.h - 2);
                /* The toggle is a key at the right end of the tune row. */
                const int kw = 14;
                if (s_quick_rect.w - kw >= 60 && !deck_taken())
                    s_kbd_btn = tui_rect_make(s_quick_rect.x + s_quick_rect.w - kw,
                                              s_quick_rect.y, kw, 1);
            }
        } else s_quick_rect = tui_rect_make(0, -1, 0, 0);
    } else s_quick_rect = tui_rect_make(0, -1, 0, 0);

    if (s_page == 1 && ls_tui_is_square() && !s_freq_keyboard) body = square_fix(sf, body);
    s_pv.row_h = FM.mode == FM_MODE_ACARS ? body.h >= 24 ? 5 : 3 : 0;
    if (s_page == 1 && FM.mode == FM_MODE_ACARS) draw_acars(sf, body);
    else if (s_page == 1 && FM.mode == FM_MODE_AIS) fm_ais_draw(sf, body);
    else if (s_page == 1 && FM.mode == FM_MODE_APRS) fm_aprs_draw(sf, body);
    else if (s_page == 1 && FM.mode == FM_MODE_SAME) fm_same_draw(sf, body);
    else if (s_page == 1 && own_page()) own_draw(sf, body);
    else if (s_page == 1) draw_pages(sf, body);
    else if (s_page == 2) draw_spectrum_page(sf, body);
    else {
        s_lcd_rect = body;
        draw_lcd(sf, body);
        if (s_band_on) draw_band(sf, band_r);
    }
    if (s_page == 1 && ls_tui_is_square() && !s_freq_keyboard && !own_page()) {
        sq_level_sample();
        const tui_rect free = FM.mode == FM_MODE_ACARS ? s_acars.free : FM.mode == FM_MODE_AIS ? fm_ais_free()
                            : FM.mode == FM_MODE_APRS ? fm_aprs_free() : FM.mode == FM_MODE_SAME ? fm_same_free() : s_pv.free;
        if (s_sq_dead) sq_dead_draw(sf, free);
        else sq_level_draw(sf, free);
    }
    /* The picture's colours belong to its own cells: off its page the grid
       has the theme's back. */
    if (!(s_page == 1 && sstv_page())) fm_sstv_view_idle();
    if (deck_frame.h > 0)
        ls_dui_group(sf, deck_frame, s_freq_keyboard ? "Frequency" : "Tuning and audio");
    if (s_quick_rect.h > 0) draw_quick_controls(sf, s_quick_rect);
    if (s_band_on && band_keys.h > 0) draw_band_keys(sf, band_keys, false);
    if (wide && s_kbd_btn.h > 0) draw_kbd_toggle(sf, s_kbd_btn);

    /* Draw navigation after the waterfall so each bar keeps a distinct hit
       slot and cannot steal the other's touch targets. */
    ls_btn_t b[N_PAGES+1];
    int nb = build_tabs(b);
    s_tab_count = nb;
    tui_rect tabs_bar = s_bar;
    if (!wide && vfo && !deck_taken() && !square)
        b[nb++] = (ls_btn_t){"KEYPAD", NULL, 't', false, false};
    if (nb == N_PAGES && tabs_bar.w < 40) { b[2].label = "SPECT"; b[3].label = "SCAN"; }
    if (!wide && nb==5) { b[2].label="SPECT"; b[3].label="SCAN"; }
    if (square) draw_square_keys(sf, s_bar);
    else if (!wide && nb==5) ls_btn_bar_radio(sf, tabs_bar, b, nb, -1, LS_BTN_SLOT_QUICK,
                                              LS_BTN_RADIO_RAISED, 1, NULL);
    else if (compact) ls_btn_tabs_flat_slot(sf, tabs_bar, b, nb, -1, LS_BTN_SLOT_QUICK);
    else ls_btn_bar_radio(sf, tabs_bar, b, nb, -1, LS_BTN_SLOT_QUICK,
                          LS_BTN_RADIO_BAR, 0, NULL);
    (void)draw_controls(sf, ctl_rect, vfo);
}

static void leave(void)
{
    tray.enabled=tray.open=s_live_face=false;
    /* Leaving under a finger still on a bar saves what it set. */
    if (ls_slider_drag_drop(&s_step_drag)) step_drag_apply(LS_SLIDER_DONE);
    s_freq_keyboard = false;
    s_freq_invalid = false;
    fm_sstv_view_idle();
    s_mem_open = s_band_on = false;
    fm_band_release();
    ls_calls_leave(); ls_wf_source_release(); lora_pager_stop(false);
}

static void enter(void)
{
    s_ctl_n = 0;      /* no key of this page is on the glass yet */
    memset(s_step_value, 0, sizeof(s_step_value));
    memset(s_levels.name, 0, sizeof(s_levels.name));
    s_freq_keyboard = false;
    s_freq_invalid = false;
    fm_same_enter();
    ls_rsel_track(LS_RSEL_FM, fm_in_use);
    ls_rsel_track(LS_RSEL_PAGER, fm_in_use);
    ls_rsel_track(LS_RSEL_ACARS, fm_in_use);
    /* Open on the receiver, not on the scanner.

       s_details was set from mode_page(), which returns 0 for LISTEN, so
       opening FM in its ordinary mode rendered the shared scan panel and
       returned before the VFO page could draw. The front door of a receiver
       was a channel list in a different interface. RADIO is still a tab away
       for when the scanner IS what you want. */
    s_details=true;
    s_last_mode = (int)FM.mode;
    s_page = mode_page(FM.mode);
    s_pv.open = false;
    s_pv.held = s_pv.missing = false;
}

static bool key_in(ls_tk_t k, char ch)
{
    if (ls_calls_active()) return ls_calls_key(k, ch);
    if (k == LS_TK_CHAR && (ch == 'b' || ch == 'B')) { audio_toggle_mute(); return true; }
    if (k >= LS_TK_F1) return false;
    if (s_details && s_page == 0 && s_freq_keyboard) {
        if (k == LS_TK_ESC) { s_freq_keyboard = false; return true; }
        if (k == LS_TK_ENTER) { freq_entry_tune(); return true; }
        if (k == LS_TK_BACKSPACE) { freq_entry_delete(); s_freq_invalid = false; return true; }
        if (k == LS_TK_CHAR && freq_key_char(ch)) return true;
    }
    if (s_details && s_page == 0 && s_mem_open) {
        static const char SLOT[] = "1234567890-=";
        const char *at = k == LS_TK_CHAR && ch ? strchr(SLOT, ch) : NULL;
        if (at) { mem_press((int)(at - SLOT)); return true; }
        if (k == LS_TK_ESC || (k == LS_TK_CHAR && (ch == 'd' || ch == 'D' || ch == 'y' || ch == 'Y'))) { s_mem_open = false; return true; }
        if (k == LS_TK_CHAR && (ch == 's' || ch == 'S')) { mem_act(0); return true; }
        if (k == LS_TK_CHAR && (ch == 'e' || ch == 'E')) { mem_act(1); return true; }
    }
    if (k == LS_TK_CHAR && ch == '5') { ls_calls_open("FM"); ls_wf_source_release(); return true; }
    if(k>=LS_TK_F1) return false;
    if(k==LS_TK_CHAR && ch>='1' && ch<='3') {s_details=true;show_page(ch-'1');return true;}
    /* R is RADIO on every page, except inside the scanner's lists, where
       R is RANGE. */
    if (k==LS_TK_CHAR && (ch=='r'||ch=='R') && (s_details || (!s_radio.lists && !s_radio.scan_choice))) {
        open_radio(); return true;
    }
    /* O is OPTIONS for the mode, on the same terms: inside the scanner's
       lists it is SCAN TYPE. */
    if (k==LS_TK_CHAR && (s_details || (!s_radio.lists && !s_radio.scan_choice)) &&
        ls_opt_key(fm_options(), ch)) return true;
    if (!s_details) {
        if (k == LS_TK_ESC && !s_radio.lists && !s_radio.scan_choice) {
            s_details = true;
            return true;
        }
        radio_view(); radio_action(ls_radio_panel_key(&s_radio,&s_view,k,ch)); return true;
    }
    if (s_page == 1 && FM.mode == FM_MODE_AIS) {
        if (fm_ais_key(k, ch)) return true;
    }
    if (s_page == 1 && FM.mode == FM_MODE_APRS) {
        if (fm_aprs_key(k, ch)) return true;
    }
    if (s_page == 1 && FM.mode == FM_MODE_SAME) {
        if (fm_same_key(k, ch)) return true;
    }
    if (s_page == 1 && own_page() && own_key(k, ch)) return true;
    if (s_page == 1 && pager_page() && ls_pager_key(k, ch)) return true;
    /* An open page is closed before ESC does anything else. */
    if (k==LS_TK_ESC && s_page==1 && s_pv.open) { s_pv.open=false; return true; }
    if (k==LS_TK_ESC) return false;
    if (k==LS_TK_CHAR && ch=='0') { s_details=false; ls_wf_source_release(); return true; }
    if (s_page == 2 &&
        (k==LS_TK_LEFT || k==LS_TK_RIGHT || (k==LS_TK_CHAR && ch==' ')))
        return ls_wf_key(k,ch);
    if (s_page == 0 && k == LS_TK_CHAR && ch == ' ' && vfo_mark()) return confirm_mark();
    if (s_page == 0 && ls_radio_tune_key(&s_tune, k, ch)) return true;
    if (s_page == 2 && k == LS_TK_CHAR && (ch == 'm' || ch == 'M'))
        return ls_wf_key(k, ch);
    if (k == LS_TK_CHAR) {
        if (ch == 'e' || ch == 'E' || ch == 'm' || ch == 'M') {
            open_mode_picker(); return true;
        }
        if (ch == 'k' || ch == 'K') { toggle_frequency_lock(); return true; }
        if (ch == 'n' || ch == 'N') { if (hf_on()) open_hf_band_picker(); else open_band_picker(); return true; }
        if (ch == 'v' || ch == 'V') { open_volume_entry(); return true; }
        if (ch == 'q' || ch == 'Q') { open_squelch_entry(); return true; }
        if (ch == 'w' || ch == 'W') { toggle_sweep(); return true; }
        /* The strip's keys: D the next mode (shift D the one before), F the
           next filter width round to the narrowest (shift F one narrower),
           G the AGC. Not on SPECTRUM, whose F G H are the waterfall's. */
        if (s_page != 2) {
            if (ch == 'd' || ch == 'D') { rx_cycle(ch == 'd' ? 1 : -1); return true; }
            if (ch == 'f') { filter_cycle(); return true; }
            if (ch == 'F') { filter_step(-1); return true; }
            if (ch == 'g' || ch == 'G') { agc_cycle(); return true; }
            /* A square face shows the waterfall here, and the strip is not up. */
            if (s_page == 0 && ls_tui_is_square() && !hf_on() && (ch == 'z' || ch == 'Z')) return ls_wf_key(k, ch);
            if (s_page == 0 && (ch == 'z' || ch == 'Z')) { fm_band_span_step(ch == 'z' ? -1 : 1); return true; }
            if (s_page == 0 && (ch == 'y' || ch == 'Y')) { mem_toggle(); return true; }
        }
        if (ch == 't' || ch == 'T') {
            if (s_page == 0) {
                scan_engine_stop(); freq_entry_clear(); s_freq_invalid = false;
                s_freq_keyboard = true;
            } else ls_quick_fire(&QUICK[0], ls_quick_grant_builtin());
            return true;
        }
        if (ch == '[' || ch == ']') {
            scan_engine_stop();
            return tune_step(ch == '[' ? -1 : 1);
        }
        const int i = ls_btn_key(ch, PAGES, N_PAGES);
        if (i >= 0) { show_page(i); return true; }
        if ((ch=='u'||ch=='U'||ch=='j'||ch=='J') && !fm_sdr_gain()) {
            fm_step_gain(ch=='u'||ch=='U' ? 1 : -1);
            return true;
        }
        /* The same controls the panel draws, so a keyboard and a thumb reach
           them by one path and cannot drift apart. Checked after the page
           keys so a digit still turns the page. */
        if (ls_quick_key(ch, QUICK, N_QUICK,
                         ls_quick_grant_builtin(), NULL)) return true;
    }
    if (s_page == 2 && ls_wf_key(k, ch)) return true;

    /* The open page owns its keys while it is up. UP/DOWN walk to the next
       message without going back to the list first, which is what reading a
       run of pages actually looks like. */
    if (s_page == 1 && s_pv.open) return rx_pages_key(&s_pv, &FM_PAGES, k);

    switch (k) {
    case LS_TK_LEFT:  if (s_page > 0) show_page(s_page - 1); return true;
    case LS_TK_RIGHT: if (s_page < N_PAGES - 1) show_page(s_page + 1); return true;
    case LS_TK_UP: case LS_TK_DOWN:
        if (s_page == 1) rx_pages_key(&s_pv, &FM_PAGES, k);
        return true;
    case LS_TK_ENTER:
        return s_page == 1 && rx_pages_key(&s_pv, &FM_PAGES, k);
    case LS_TK_CHAR:
        if (s_page == 1 && (ch == 'z' || ch == 'Z')) { s_pv.full = !s_pv.full; return true; }
        return false;
    default: return false;
    }
}

static bool touch_in(int col, int row)
{
    if (ls_calls_active()) return ls_calls_touch(col, row);
    if (!s_details && ls_tui_compact()) {
        /* Desk: the toolbar and the view tabs drawn over the scanner. */
        if (ls_btn_in_bar(s_controls, LS_BTN_SLOT_SCREEN, col, row))
            return control_action(ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN));
        if (ls_btn_in_bar(s_bar, LS_BTN_SLOT_QUICK, col, row)) {
            const int slot = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
            if (slot == s_tab_count && s_page == 0 && !ls_tui_is_wide()) { toggle_freq_keyboard(); return true; }
        if (slot >= 0 && slot < s_tab_count) { s_details = true; show_page(s_tab_page[slot]); }
            return true;
        }
    }
    if (!s_details && ls_tui_is_square()) {
        if (tui_rect_contains(s_bar, col, row)) {
            const int id = ls_sq_keys_hit(s_bar, s_sq_key, s_sq_n, col, row);
            if (id >= 0) { s_details = true; show_page(id); }
            return true;
        }
        if (row >= LS_DECK_ROW) return control_action(ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN));
    }
    if (!s_details) { radio_view(); radio_action(ls_radio_panel_touch(&s_radio,&s_view,col,row)); return true; }
    if (tui_rect_contains(s_mark_key, col, row))
        return s_page==2 ? ls_wf_key(LS_TK_CHAR,'y') : confirm_mark();
    /* Checked first: it shares a row band with s_bar in portrait and with
       s_quick_rect in landscape, and both of those claim their whole band
       regardless of column. */
    if (ls_tui_is_square() && square_touch(col, row)) return true;
    if (s_page == 0 && (tui_rect_contains(s_kbd_btn, col, row) ||
                        (ls_tui_is_square() && tui_rect_contains(s_lcd_rect, col, row) && !s_freq_keyboard))) {
        toggle_freq_keyboard();
        return true;
    }
    if (ls_btn_in_bar(s_controls, LS_BTN_SLOT_SCREEN, col, row))
        return control_action(ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN));
    /* The no-dongle line is drawn by draw_lcd only; its last spot must not
       take a tap on a page that does not show it. */
    if (s_page != 1 && s_page != 2 &&
        ls_rsel_sdr_missing_touch(col, row, fm_job(), radio_chosen, lr_offer_take)) return true;
    if (row >= s_bar.y && row < s_bar.y + s_bar.h) {
        const int slot = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
        if (slot == s_tab_count && s_page == 0 && !ls_tui_is_wide()) { toggle_freq_keyboard(); return true; }
        if (slot >= 0 && slot < s_tab_count) { show_page(s_tab_page[slot]); return true; }
        return true;
    }
    if (s_page == 0 && s_band_on) {
        const fm_band_rx_t b = band_rx();
        const fm_band_act_t a = fm_band_touch(&b, col, row);
        if (a.did == FM_BAND_TUNE && b.deaf) { open_band_picker(); return true; }
        if (a.did != FM_BAND_NONE) { band_act(a); return true; }
        if (band_key_touch(col, row)) return true;
    }
    if (s_quick_rect.h > 0 && row >= s_quick_rect.y &&
        row < s_quick_rect.y + s_quick_rect.h) {
        if (s_page == 0 && s_freq_keyboard) return freq_keyboard_touch(col, row);
        step_touch(col, row);
        return true;
    }
    /* Spectrum is the sole FM plot view; VFO rows belong to the quick controls. */
    if (s_page == 2) {
        const char id = ls_tui_is_square() && row < LS_DECK_ROW ? ls_sq_falls_hit(&s_falls, col, row) : 0;
        return id ? ls_wf_key(LS_TK_CHAR, id) : ls_wf_touch(col, row);
    }

    if (s_page == 1 && FM.mode == FM_MODE_AIS) return fm_ais_touch(col, row);
    if (s_page == 1 && FM.mode == FM_MODE_APRS) return fm_aprs_touch(col, row);
    if (s_page == 1 && FM.mode == FM_MODE_SAME) return fm_same_touch(col, row);
    if (s_page == 1 && own_page()) return own_touch(col, row);
    if (s_page == 1 && pager_page() && ls_pager_touch(col, row)) return true;
    if (s_page == 1 && FM.mode == FM_MODE_ACARS && ls_tui_is_square()) return acars_square_touch(col, row);
    if (s_page == 1 && rx_pages_touch(&s_pv, &FM_PAGES, col, row)) return true;
    return false;
}

/* The selection is re-found before a key or tap acts on it and noted again
   after, whichever of the many places in them moved it. */

/* ------------------------------------------------------------ desk menu -- */

/* A desk window: FM's own menu bar (Radio, View, Tune) at the top, the
   desk's Desk / Window / Help hung after it. Every key the toolbar drops at
   Small (HERE, MUTE, CALLS ...) has a row here; a row runs the same key the
   keyboard would, so the menus and the keys never disagree. */
static bool key(ls_tk_t k, char ch);
static bool key_main(ls_tk_t k, char ch);
#if LS_TUI_HAS_COMPACT
static const char *const FM_MENUS[] = { "Radio", "View", "Tune" };
#define FM_NMENUS 3
EXT_RAM_BSS_ATTR static ls_dui_menu_t s_fm_menu;
static int16_t s_fm_bar_x[FM_NMENUS + 1];
static tui_rect s_fm_bar_row = { 0, -1, 0, 0 };
/* A row's id: a character key, or 256 + a named key. */
#define FM_MK(k) (256 + (int)(k))

static void fm_menu_build(int which)
{
    ls_dui_menu_t *m = &s_fm_menu;
    ls_dui_menu_begin(m);
    if (which == 0) {
        ls_dui_menu_item(m, "Mode...", "E", 'e', 0);
        ls_dui_menu_item(m, "Next mode", "D", 'd', 0);
        ls_dui_menu_item(m, "Next filter width", "F", 'f', filter_why_not(rx_now()) ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "AGC fast / slow / off", "G", 'g', agc_live(rx_now()) ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Band...", "N", 'n', 0);
        ls_dui_menu_item(m, "Radio...", "R", 'r', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Lock the frequency", "K", 'k', lakeshark_fm_frequency_locked() ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Mute", "B", 'b', audio_is_muted() ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Volume...", "V", 'v', 0);
        ls_dui_menu_item(m, "Squelch...", "Q", 'q', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Recorded calls", "5", '5', 0);
        ls_dui_menu_item(m, "Here: packs nearby...", "7", '7', 0);
        ls_dui_menu_item(m, "Options...", "O", 'o', ls_opt_count(fm_options()) ? 0 : LS_DUI_OFF);
    } else if (which == 1) {
        ls_dui_menu_item(m, "Receiver (VFO)", "1", '1', s_details && s_page == 0 ? LS_DUI_CHECK : 0);
        if (pager_mode() || own_page())
            ls_dui_menu_item(m, "Decoded pages", "2", '2', s_details && s_page == 1 ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Spectrum", "3", '3', s_details && s_page == 2 ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Scanner", "0", '0', !s_details ? LS_DUI_CHECK : 0);
    } else {
        ls_dui_menu_item(m, "Type a frequency...", "T", 't', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Step down", "[", '[', 0);
        ls_dui_menu_item(m, "Step up", "]", ']', 0);
        ls_dui_menu_item(m, "Seek down", ",", ',', 0);
        ls_dui_menu_item(m, "Seek up", ".", '.', 0);
        ls_dui_menu_item(m, "Step size", "/", '/', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Sweep the band", "W", 'w', 0);
    }
}

static void fm_menu_open(int which)
{
    if (which < 0) which = FM_NMENUS - 1;
    if (which >= FM_NMENUS) which = 0;
    fm_menu_build(which);
    ls_dui_menu_open(&s_fm_menu, s_fm_bar_x[which], s_fm_bar_row.y + 1, which, TUI_CYAN);
}

static void fm_menu_result(int r)
{
    if (r == LS_DUI_PREV) fm_menu_open(s_fm_menu.pop.bar - 1);
    else if (r == LS_DUI_NEXT) fm_menu_open(s_fm_menu.pop.bar + 1);
    else if (r >= FM_MK(0)) key((ls_tk_t)(r - FM_MK(0)), 0);
    else if (r > 0) key(LS_TK_CHAR, (char)r);
}

static void draw(tui_surface *sf, tui_rect area)
{
    if (!ls_tui_compact() || area.h < 12) {
        s_fm_bar_row = tui_rect_make(0, -1, 0, 0);
        s_fm_menu.pop.open = false;
        draw_body(sf, area);
        return;
    }
    s_fm_bar_row = tui_rect_make(area.x, area.y, area.w, 1);
    draw_body(sf, tui_rect_make(area.x, area.y + 1, area.w, area.h - 1));
    ls_dui_bar_draw(sf, s_fm_bar_row, FM_MENUS, FM_NMENUS, s_fm_menu.pop.open ? s_fm_menu.pop.bar : -1,
                    TUI_CYAN, s_fm_bar_x);
    /* The tuned frequency on a small VFD in the bar's corner. */
    char text[24];
    snprintf(text, sizeof(text), "%.4f MHz", FM.freq_hz / 1e6);
    const int x = area.x + area.w - (int)strlen(text) - 3;
    if (!s_spectrum_freq.h && x > s_fm_bar_x[FM_NMENUS] + 22)
        ls_dui_vfd(sf, tui_rect_make(x, area.y, (int)strlen(text) + 2, 1), text, LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
    ls_dui_popup_draw(sf, area, &s_fm_menu.pop);
}

static bool fm_menu_key(ls_tk_t k, char ch)
{
    if (s_fm_bar_row.y < 0) return false;
    if (s_fm_menu.pop.open) { fm_menu_result(ls_dui_popup_key(&s_fm_menu.pop, k, ch)); return true; }
    if (k == LS_TK_CHAR && (ls_tui_input_mods() & LS_IMOD_ALT)) {
        const char low = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        const char *p = low ? strchr("rvt", low) : NULL;
        if (p) { fm_menu_open((int)(p - "rvt")); return true; }
    }
    return false;
}

static bool fm_menu_touch(int col, int row)
{
    if (s_fm_bar_row.y < 0) return false;
    if (s_fm_menu.pop.open) {
        const int bar = s_fm_menu.pop.bar;
        const int r = ls_dui_popup_tap(&s_fm_menu.pop, col, row);
        if (r == LS_DUI_CLOSED && row == s_fm_bar_row.y) {
            const int i = ls_dui_bar_hit(s_fm_bar_x, FM_NMENUS, col);
            if (i >= 0 && i != bar) fm_menu_open(i);
        } else fm_menu_result(r);
        return true;
    }
    if (row == s_fm_bar_row.y) {
        const int i = ls_dui_bar_hit(s_fm_bar_x, FM_NMENUS, col);
        if (i >= 0) fm_menu_open(i);
        return true;
    }
    return false;
}
#else   /* no desk in this build: no menu bar */
static void draw(tui_surface *sf, tui_rect area) { draw_body(sf, area); }
static bool fm_menu_key(ls_tk_t k, char ch) { (void)k; (void)ch; return false; }
static bool fm_menu_touch(int col, int row) { (void)col; (void)row; return false; }
#endif

static bool key(ls_tk_t k, char ch)
{
    if (ls_rf_key(&tray,k,ch,ls_rf_adjust)) return true;
    if (s_live_face && k==LS_TK_CHAR && ch==' ') return ls_wf_key(k,ch);
    if (fm_menu_key(k, ch)) return true;
    return key_main(k, ch);
}

static bool key_main(ls_tk_t k, char ch)
{
    if (ls_here_up(&HERE)) return ls_here_key(k, ch);
    if (k == LS_TK_CHAR && (ch == 'x' || ch == 'X') && s_free.w && free_sdr()) return true;
    if (k == LS_TK_CHAR && ch == '7' && s_details && !s_freq_keyboard && !ls_calls_active()) { here_open(); return true; }
    rx_pages_refind(&s_pv, &FM_PAGES);
    const bool handled = key_in(k, ch);
    rx_pages_remember(&s_pv, &FM_PAGES);
    return handled;
}

static bool touch(int col, int row)
{
    if (ls_rf_touch(&tray,col,row,ls_rf_adjust)) return true;
    if (!s_freq_keyboard && tui_rect_contains(s_spectrum_freq,col,row)) {
        ls_rf_adjust('D',1);
        return true;
    }
    if (s_live_face) {
        if (tui_rect_contains(s_mark_key,col,row)) return ls_wf_key(LS_TK_CHAR,'y');
        if (square_touch(col,row)) return true;
        if (!s_page && tui_rect_contains(s_quick_rect,col,row))
            return ls_radio_tune_touch(&s_tune,col,row);
        if (s_page==2) {
            char id=ls_sq_falls_hit(&s_falls,col,row);
            if (id) return ls_wf_key(LS_TK_CHAR,id);
        }
        return ls_wf_touch(col,row);
    }
    if (fm_menu_touch(col, row)) return true;
    if (s_free.w && tui_rect_contains(s_free, col, row)) { (void)free_sdr(); return true; }
    if (ls_here_up(&HERE)) return ls_here_touch(col, row);
    rx_pages_refind(&s_pv, &FM_PAGES);
    const bool handled = touch_in(col, row);
    rx_pages_remember(&s_pv, &FM_PAGES);
    return handled;
}

const ls_tui_screen_t ls_scr_fm = {
    /* the VFO, the sweep and the pager pages are all this receiver. The
       firmware's mode (`radio`), the app's id "fm" and its settings keep the
       old name; what the user reads is RECEIVER - not RADIO, which is the
       hardware picker on R. */
    .radio = "FM",
    .name = "RECEIVER",
    .hint = s_hint,
    .enter = enter,
    .leave = leave,
    .diff_switch = true,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
};
