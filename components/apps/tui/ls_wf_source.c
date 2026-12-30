/* See ls_wf_source.h. The glue between a receiver and the widget. */
#include "radio/rx_gain.h"
#pragma weak rx_lr_bind
#include "ls_wf_source.h"
#include "ls_field.h"
#include "ls_radio_select.h"
#include "lr_iq_spectrum.h"
#include "ls_floor.h"
#include "lr_wf_session.h"
#include "lr_chip_wf.h"
#include "ls_lora_lr20xx.h"
#include "scan_engine.h"

#include <string.h>
#include <stdatomic.h>

#include "esp_timer.h"
#include "esp_attr.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif
#include <stdio.h>

#include "ls_waterfall.h"

#include "ls_lora.h"
#include "ls_mesh.h"
#include "ls_tui_screen.h"
#include "lakeshark_backend.h"

#include "p25_state.h"
#include "iq_app_control.h"
#include "apps/p25/p25_spectrum.h"
#include "apps/fm/fm_state.h"
#include "apps/fm/fm_spectrum.h"
#include "apps/fm/fm_pan.h"
#include "apps/fm/fm_hf.h"
#include "radio/ls_radio_hf.h"
#include "apps/p25/p25_program.h"
#include "apps/p25/p25_profile.h"
#include "ls_cold.h"
#include "ls_textpack.h"
#include "ls_slide.h"
#include "w16_spec.h"

static ls_wf_src_t s_want = LS_WF_SRC_AUTO;
static ls_wf_src_t s_active;
static bool s_lr_mode, s_lr_owned, s_lora_band_set;
/* LR WIDE SPAN view asked for; when a span row last showed (0: not now). */
static bool s_lr_span;
static uint32_t s_lr_span_seen_ms;
static uint32_t s_live_seq, s_live_center, s_live_span, s_view_hz;
static ls_wf_owner_t s_live_owner;
/* The standalone LR view computed by the radio itself (lr_chip_wf.h). Weak:
   host builds of this file have no radio and keep the I/Q session. */
#pragma weak lr_chip_wf_start
#pragma weak lr_chip_wf_stop
#pragma weak lr_chip_wf_try_stop
#pragma weak lr_chip_wf_read
static uint32_t s_chip_failed_hz;
static bool s_chip_owned, s_chip_off;
#ifdef ESP_PLATFORM
enum { CLOSE_CHIP = 1, CLOSE_IQ = 2, CLOSE_MESH = 4 };
static atomic_uint s_close;
static void *s_close_task;       /* who took the mesh's radio: the screen, not the worker that closes */
extern void ls_tui_radio_wake(void) __attribute__((weak));
#endif

bool ls_wf_source_close_pending(void)
{
#ifdef ESP_PLATFORM
    return atomic_load(&s_close) != 0;
#else
    return false;
#endif
}
/* `wf` console counters: pumps, asks for the mesh's radio, asks it granted. */
static uint32_t s_visits, s_visit_ms;
uint32_t ls_wf_source_visits(uint32_t *last_ms)
{
    *last_ms = s_visit_ms;
    return s_visits;
}
static uint32_t s_dbg_pumps, s_dbg_hold_asks, s_dbg_hold_ok, s_dbg_stops, s_dbg_row_ms;
size_t ls_wf_source_format_status(char *buf, size_t n, uint32_t stops, uint32_t row_ms,
                                  uint32_t pumps, uint32_t asks, uint32_t granted,
                                  const char *reason)
{
    int len = snprintf(buf, n, "WFSRC stops=%lu last_sweep_row_ms=%lu\n"
                               "WFSRC pumps=%lu mesh_asks=%lu granted=%lu reason=\"%s\"\n",
                       (unsigned long)stops, (unsigned long)row_ms, (unsigned long)pumps,
                       (unsigned long)asks, (unsigned long)granted, reason ? reason : "-");
    return len < 0 ? 0 : (size_t)len;
}
void ls_wf_source_lr_chip(bool on) { s_chip_off = !on; s_chip_failed_hz = 0; }
bool ls_wf_source_lr_chip_get(void) { return lr_chip_wf_start && !s_chip_off; }
void ls_wf_source_view(uint32_t hz) { s_view_hz = hz; }
static bool lr_only(void)
{
    ls_rsel_hw_t hw;
    ls_rsel_hw(&hw);
    return hw.present[LS_RSEL_LORA] && hw.lora_lr20xx &&
           !hw.present[LS_RSEL_SDR_RTL] && !hw.present[LS_RSEL_SDR_HACKRF];
}
#if LS_HAS_SLIDES || LS_W16_HOST
#pragma weak ls_w16_spec_ask
#pragma weak ls_w16_spec_stop
#pragma weak ls_w16_spec_read
#pragma weak ls_w16_present
bool ls_w16_present(void);
static bool s_w16_on;
/* Beside the board's own radio the W16 sweeps only when RADIOS says so; the
   board's radio then stays with the mesh. */
static bool s_w16_use;
bool ls_wf_source_w16(void) { return ls_w16_spec_ask && ls_w16_present && ls_w16_present() && (s_w16_use || !ls_lora_present()); }
#else
bool ls_wf_source_w16(void) { return false; }
#endif
static ls_wf_idle_t s_idle;
static const char *s_idle_reason;
ls_wf_idle_t ls_wf_source_idle(void) { return s_idle; }
const char *ls_wf_source_idle_reason(void) { return s_idle_reason; }
size_t ls_wf_source_status(char *buf, size_t n)
{
    return ls_wf_source_format_status(buf, n, s_dbg_stops, s_dbg_row_ms, s_dbg_pumps,
                                      s_dbg_hold_asks, s_dbg_hold_ok, s_idle_reason);
}
static bool idle(ls_wf_idle_t status, const char *reason)
{
    s_idle = status; s_idle_reason = reason;
    return false;
}

/* The measurement each source last pushed, so the same one is never pushed twice. */

static uint32_t s_fm_sweeps;
static bool     s_fm_seq_have;
static bool s_fm_was_live;
static int s_fm_preview_idx = -1;

/* One scratch frame, reused. 256 floats is a kilobyte and it is the widest
   the widget will take, so nothing here has to know the panel width. */
static EXT_RAM_BSS_ATTR float s_bins[LS_WF_BINS_MAX];

/* The decoder AUTO last fed a row from, and when. A decoder that restarts its
   IQ stream reads as stopped for a moment (no receiver, no IQ centre); on an
   LR-only board AUTO would then fall to the LoRa view, claim the chip and hand
   the waterfall a new owner, and the FM or P25 row that follows would take it
   back and clear the history again. Holding the decoder through the restart
   keeps the picture and leaves the chip to the decoder. */
#define AUTO_HOLD_MS 2000u
static ls_wf_src_t s_last_src = LS_WF_SRC_AUTO;
static uint32_t    s_last_src_ms;

void ls_wf_source_select(ls_wf_src_t src)
{
    if (src >= LS_WF_SRC__COUNT) src = LS_WF_SRC_AUTO;
    if (src == s_want) return;
    s_chip_failed_hz = 0;
    s_want = src;
    s_last_src = LS_WF_SRC_AUTO;
    s_live_owner = LS_WF_OWNER_NONE;

    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    /* And FM's place in its sweep count goes with it, so the first
       FM row after a selection is a sweep that finished while this was
       watching - not whatever was left in scan_db from the last time. */
    s_fm_seq_have = false;
}

static bool p25_running(void);
static bool fm_running(void);
static bool app_uses_lr(ls_rsel_job_t job)
{
    ls_rsel_hw_t hw;
    ls_rsel_hw(&hw);
    return hw.present[LS_RSEL_LORA] && hw.lora_lr20xx &&
           ls_rsel_effective(job) == LS_RSEL_LORA;
}
static bool fm_lr_tapping(void)
{
    return FM.lr_iq_active || (app_uses_lr(LS_RSEL_FM) && fm_running());
}
ls_wf_src_t ls_wf_source_get(void)
{
    /* Keep the app identity: its effective receiver decides which IQ feed to tap. */
    if (s_want == LS_WF_SRC_AUTO) {
        if (p25_running() || P25.lr_iq_active) return LS_WF_SRC_P25;
        if (fm_running() || FM.lr_iq_active) return LS_WF_SRC_FM;
        if (lr_spec_center()) return LS_WF_SRC_LORA;
        if (s_last_src != LS_WF_SRC_AUTO &&
            (uint32_t)(esp_timer_get_time() / 1000) - s_last_src_ms < AUTO_HOLD_MS)
            return s_last_src;
    }
    if (s_want == LS_WF_SRC_P25 && P25.lr_iq_active) return LS_WF_SRC_P25;
    if (s_want == LS_WF_SRC_FM && FM.lr_iq_active) return LS_WF_SRC_FM;
    /* An explicit decoder view must never start a standalone LoRa scan
       while its receiver is starting or recovering. AUTO may own a view. */
    if (s_want != LS_WF_SRC_AUTO) return s_want;
    if ((lr_only() || ls_wf_source_w16()) && !p25_running() && !fm_running()) return LS_WF_SRC_LORA;
    return p25_running() ? LS_WF_SRC_P25
         : fm_running() ? LS_WF_SRC_FM : LS_WF_SRC_AUTO;
}

const char *ls_wf_source_name(void)
{
    if (s_active == LS_WF_SRC_AUTO) return "none";
    if (s_active == LS_WF_SRC_FM && s_lr_mode && s_live_owner == LS_WF_OWNER_LORA)
        return "LR IQ";
    return ls_wf_source_label(s_active);
}

const char *ls_wf_source_label(ls_wf_src_t src)
{
    switch (src) {
    case LS_WF_SRC_P25:  return "P25";
    case LS_WF_SRC_FM:   return "FM";
    case LS_WF_SRC_LORA: return ls_wf_source_w16() ? "W16" : s_chip_owned ? "LR CHIP" : s_lr_mode ? "LR IQ" : "LR SWEEP";
    default:             return "AUTO";
    }
}

static uint32_t s_lora_min_hz = 902000000u;
static uint32_t s_lora_max_hz = 928000000u;
/* When the LoRa row being built began, or 0 when none is. Up here
   because a band change starts the next row over. */
static int64_t  s_lora_row_t0;

/* THE WINDOW THE SWEEP IS DRAWN THROUGH, tracked rather than fixed.

   A fixed -130/-40 was the original. A quiet ISM band is about
   thirteen decibels wide - a measured 902-928 sweep read -107 to -94 -
   so the whole band arrived inside a seventh of a ninety decibel
   window, low in it. The renderer then estimates its floor as the 25th
   percentile less six, which on a distribution that tight lands above
   the weakest bins: nineteen of sixty-four drawn as nothing, five of
   sixteen levels ever reached. Measured, on the board, with tui cost.

   Per-row minimum and maximum was tried next and was worse. Every row
   gets its own scale, so identical noise renders at a different
   brightness depending on whether that row happened to catch a peak,
   and the history stops being comparable - which is the whole point of
   a waterfall rather than a spectrum.

   So: tracked across rows and moved an eighth of the way each time,
   the same smoothing the renderer uses on its own window. The band
   sets the scale, and it sets it slowly enough that two rows a second
   apart still mean the same thing. Reset on a band change, because the
   next band is not this one. */
static float s_lora_floor_db = -120.0f, s_lora_top_db = -60.0f;
static bool  s_lora_window_seeded;

/* Parking clears the live binding. The selector remembers the part
   that answered this boot until the next probe. The scan or configure
   path wakes it only after lora_hold has obtained the lease. */
static uint32_t wf_caps(void)
{
    if (ls_lora_present()) return ls_lora_caps();
    ls_rsel_hw_t hw;
    ls_rsel_hw(&hw);
    return hw.present[LS_RSEL_LORA] ? hw.lora_caps : 0;
}

void ls_wf_source_lora_band(uint32_t min_hz, uint32_t max_hz)
{
    if (max_hz <= min_hz) return;
    if (ls_wf_source_w16() ? max_hz - min_hz > W16_SPEC_MAX_HZ : !ls_lora_rx_range_ok(wf_caps(), min_hz, max_hz)) return;
    s_view_hz = 0;                 /* BAND supersedes a previous marker tune. */
    s_lora_band_set = true;
    s_lora_min_hz = min_hz;
    s_lora_max_hz = max_hz;
}

void ls_wf_source_lora_band_get(uint32_t *min_hz, uint32_t *max_hz)
{
    if (min_hz) *min_hz = s_lora_min_hz;
    if (max_hz) *max_hz = s_lora_max_hz;
}

/* What can NEVER run, which is a much shorter list than it looks. */

/* ------------------------------------------------------------- presets -- */

typedef struct {
    const char *name;
    uint32_t    lo_hz;
    uint32_t    hi_hz;
} wf_band_t;

/* The first six are every LoRa chip's. After them, the bands only a part
   that sweeps past 960 MHz can reach, in the order the capabilities unlock
   them: the rest of the LF input, then the HF input. */
static const wf_band_t LORA_BANDS[] = {
    { "mesh watch",  909500000u, 911500000u },
    { "US915 ISM",   LS_MESH_US915_MIN_HZ, LS_MESH_US915_MAX_HZ },
    { "EU868",       863000000u, 870000000u },
    { "433 ISM",     433050000u, 434790000u },
    { "315 remotes", 314000000u, 316000000u },
    { "full range",  150000000u, 960000000u },
    { "aviation",    960000000u, 1100000000u },
    { "LF input",    150000000u, 1100000000u },
    { "GPS L1",     1570000000u, 1581000000u },
    { "Iridium",    1616000000u, 1626500000u },
    { "2.4G ISM",   2400000000u, 2483500000u },
    { "HF input",   1500000000u, 2500000000u },
    /* Past the datasheet: the LR2021's measured reach (LS_LORA_CAP_RX_EXT).
       Appended, so the bands above keep their places. */
    { "airband",     108000000u, 137000000u },
    { "FM bcast",     88000000u, 108000000u },
    { "L band",     1100000000u, 1499000000u },
    { "LF reach",     84000000u, 1499000000u },
    { "2.5-2.7G",   2500000000u, 2740000000u },
    { "HF reach",   1500000000u, 2740000000u },
};
#define LORA_BAND_ALL ((int)(sizeof(LORA_BANDS) / sizeof(LORA_BANDS[0])))
#define LORA_BAND_SX  6
#define LORA_BAND_LF  8
#define LORA_BAND_HF  12

/* How many of LORA_BANDS the radio fitted can sweep. */
static int lora_band_n(void)
{
    const uint32_t caps = wf_caps();
    if (!(caps & LS_LORA_CAP_RX_WIDE)) return LORA_BAND_SX;
    if (!(caps & LS_LORA_CAP_BAND_1G5_2G5)) return LORA_BAND_LF;
    return (caps & LS_LORA_CAP_RX_EXT) ? LORA_BAND_ALL : LORA_BAND_HF;
}
#define LORA_BAND_N lora_band_n()

static const wf_band_t FM_BANDS[] = {
    { "VHF land",    150000000u, 162000000u },
    { "FM bcast",     88000000u, 108000000u },
    { "Air AM",      118000000u, 137000000u },
    { "2 m ham",     144000000u, 148000000u },
    { "marine",      156000000u, 162000000u },
    { "UHF land",    450000000u, 470000000u },
    { "70 cm ham",   420000000u, 450000000u },
    { "pagers",      929000000u, 932000000u },
    { "Mil air AM",  225000000u, 400000000u },
    { "CB AM",        26965000u,  27405000u },
    { "10m AM",       29000000u,  29200000u },
    { "NOAA 162.400", 162400000u, 162400000u },
    { "NOAA 162.425", 162425000u, 162425000u },
    { "NOAA 162.450", 162450000u, 162450000u },
    { "NOAA 162.475", 162475000u, 162475000u },
    { "NOAA 162.500", 162500000u, 162500000u },
    { "NOAA 162.525", 162525000u, 162525000u },
    { "NOAA 162.550", 162550000u, 162550000u },

};
/* How each of them is received: what BAND puts the receiver in. */
static const uint8_t FM_BAND_RX[] = {
    FM_RX_NFM, FM_RX_WFM, FM_RX_AM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_AM, FM_RX_AM, FM_RX_AM,
    FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM, FM_RX_NFM,
};
_Static_assert(sizeof(FM_BAND_RX) == sizeof(FM_BANDS) / sizeof(FM_BANDS[0]), "a mode for every band");
/* A decoder or a sweep goes on in the new band. A listener gets the band's own
   mode, but whoever chose sideband or CW keeps it. */
static bool band_changes_rx(int rx, int want)
{
    if (rx < 0 || rx == want) return false;
    if (want == FM_RX_WFM) return true;
    if (want == FM_RX_AM) return rx == FM_RX_NFM || rx == FM_RX_WFM;
    return rx == FM_RX_WFM || rx == FM_RX_AM || rx == FM_RX_SAM;
}
#define FM_BAND_N ((int)(sizeof(FM_BANDS) / sizeof(FM_BANDS[0])))

#if LS_HAS_SLIDES || LS_W16_HOST
/* The W16: no more than 200 MHz a survey, and its aerials are for 915 MHz and
   2.4 GHz, so those come first, the quick ones on top. */
static const wf_band_t W16_BANDS[] = {
    { "LAKE TV",     913000000u, 917000000u },
    { "mesh watch",  909500000u, 911500000u },
    { "US915 ISM",   LS_MESH_US915_MIN_HZ, LS_MESH_US915_MAX_HZ },
    { "2.4G ISM",   2400000000u, 2483500000u },
    { "EU868",       863000000u, 870000000u },
    { "800 trunked", 851000000u, 869000000u },
    { "UHF land",    450000000u, 470000000u },
    { "433 ISM",     433050000u, 434790000u },
    { "315 remotes", 314000000u, 316000000u },
    { "VHF land",    150000000u, 174000000u },
};
#endif
static const wf_band_t *band_table(ls_wf_src_t src, int *n)
{
#if LS_HAS_SLIDES || LS_W16_HOST
    if (src == LS_WF_SRC_LORA && ls_wf_source_w16()) { *n = sizeof(W16_BANDS) / sizeof(W16_BANDS[0]); return W16_BANDS; }
#endif
    switch (src) {
    case LS_WF_SRC_LORA: *n = LORA_BAND_N; return LORA_BANDS;
    case LS_WF_SRC_FM:   *n = FM_BAND_N;   return FM_BANDS;
    default:             *n = 0;           return NULL;
    }
}

static int p25_control_count(void)
{
    const p25_program_t *pg = p25_program_session();
    if (!pg || !pg->active_valid) return 0;
    return (int)pg->active.control_count;
}

LS_COLD int ls_wf_preset_count(ls_wf_src_t src)
{
    int n = 0;
    if (band_table(src, &n)) return n;
    if (src == LS_WF_SRC_P25) return p25_control_count();
    return 0;
}

LS_COLD const char *ls_wf_preset_none(ls_wf_src_t src)
{
    if (src == LS_WF_SRC_P25 && p25_control_count() == 0)
        return "no profile loaded - put one on the card";
    if (ls_wf_preset_count(src) == 0) return "nothing to point this at";
    return NULL;
}

static char s_pre_label[24];
static char s_pre_detail[16];

LS_COLD const char *ls_wf_preset_label(ls_wf_src_t src, int i)
{
    int n = 0;
    const wf_band_t *t = band_table(src, &n);
    if (t) {
        if (i < 0 || i >= n) return "";
        return t[i].name;
    }
    if (src == LS_WF_SRC_P25) {
        const p25_program_t *pg = p25_program_session();
        if (!pg || i < 0 || i >= (int)pg->active.control_count) return "";
        snprintf(s_pre_label, sizeof(s_pre_label), "%.4f MHz%s",
                 (double)pg->active.control_channels[i] / 1e6,
                 i == (int)pg->selected_control ? " *" : "");
        return s_pre_label;
    }
    return "";
}

LS_COLD const char *ls_wf_preset_detail(ls_wf_src_t src, int i)
{
    int n = 0;
    const wf_band_t *t = band_table(src, &n);
    if (t) {
        if (i < 0 || i >= n) return "";
        /* The span, not the endpoints: the endpoints are most of the label's
           information already and twelve columns will not hold both. */
        const bool fractional = t[i].lo_hz % 1000000u || t[i].hi_hz % 1000000u;
        /* Above 1 GHz a third decimal no longer fits, and the bands there are
           never closer than 100 kHz. */
        const bool ghz = t[i].hi_hz >= 1000000000u;
        /* A single channel (NOAA weather) is one frequency, not a span. */
        snprintf(s_pre_detail, sizeof(s_pre_detail),
                 t[i].lo_hz == t[i].hi_hz ? "%.3f MHz" :
                 !fractional ? "%.0f-%.0f" : ghz ? "%.1f-%.1f" : "%.3f-%.3f",
                 t[i].lo_hz / 1e6, t[i].hi_hz / 1e6);
        return s_pre_detail;
    }
    if (src == LS_WF_SRC_P25) return "control";
    return "";
}

LS_COLD bool ls_wf_preset_apply(ls_wf_src_t src, int i)
{
    int n = 0;
    const wf_band_t *t = band_table(src, &n);
    if (t) {
        if (i < 0 || i >= n) return false;
        if (src == LS_WF_SRC_LORA) {
            ls_wf_source_lora_band(t[i].lo_hz, t[i].hi_hz);

            /* The PICTURE restarts, once; the radio is retuned in place. */

            ls_wf_claim(LS_WF_OWNER_NONE, NULL);
            s_lora_row_t0 = 0;
            s_lora_window_seeded = false;
            return true;
        }
        /* The frequency lock follows, as it does for a typed frequency: a
           locked receiver refuses the tune, so it opens for that long. */
        const bool locked = lakeshark_fm_frequency_locked();
        if (locked) lakeshark_fm_frequency_lock(false);
        if (t[i].lo_hz == t[i].hi_hz) {
            /* A tune asked for while a mode change waits lands with it. Out of a
               sweep the tune comes first: the sweep hands it on to the next mode. */
            const bool sweep = FM.mode == FM_MODE_SCAN;
            if (sweep) lakeshark_fm_set_freq(t[i].lo_hz);
            if (lakeshark_fm_rx() != FM_RX_NFM) lakeshark_fm_set_rx(FM_RX_NFM);
            if (!sweep) lakeshark_fm_set_freq(t[i].lo_hz);
        } else if (FM.mode == FM_MODE_AIS) {
            /* It hears one centre and nothing else: no band can be picked in it. */
            lakeshark_fm_set_rx(FM_BAND_RX[i]);
            lakeshark_fm_set_freq(t[i].lo_hz + (t[i].hi_hz - t[i].lo_hz) / 2);
        } else if (FM.mode != FM_MODE_SCAN && band_changes_rx(lakeshark_fm_rx(), FM_BAND_RX[i])) {
            lakeshark_fm_set_rx(FM_BAND_RX[i]);
        }
        if (t[i].lo_hz != t[i].hi_hz) {         /* one channel is nothing to sweep: that range stays */
            FM.scan_start_hz = t[i].lo_hz;
            FM.scan_stop_hz  = t[i].hi_hz;
            if (FM.mode == FM_MODE_SCAN) lakeshark_fm_scan_restart();
        }
        if (FM.mode != FM_MODE_SCAN && (FM.freq_hz < t[i].lo_hz || FM.freq_hz > t[i].hi_hz)) {
            lakeshark_fm_set_freq(t[i].lo_hz + (t[i].hi_hz - t[i].lo_hz) / 2);
        }
        if (locked) lakeshark_fm_frequency_lock(true);
        ls_wf_claim(LS_WF_OWNER_NONE, NULL);
        s_fm_seq_have = false;   /* see ls_wf_source_select */
        return true;
    }
    if (src == LS_WF_SRC_P25) {
        const p25_program_t *pg = p25_program_session();
        if (!pg || i < 0 || i >= (int)pg->active.control_count) return false;

        const int delta = i - (int)pg->selected_control;
        if (delta) p25_program_step_control_now(delta);
        return true;
    }
    return false;
}

static fm_mode_t s_fm_live_mode = FM_MODE_LISTEN;

void ls_wf_fm_sweep(bool on)
{
    if (on && FM.mode != FM_MODE_SCAN) s_fm_live_mode = FM.mode;
    if (on && lakeshark_fm_frequency_locked()) {
        /* LOCK means centre, not "start again at the VHF default". Preserve
           the selected span but centre it on the carrier the user typed. */
        const uint32_t center = lakeshark_fm_frequency_lock_hz();
        uint32_t span = FM.scan_stop_hz > FM.scan_start_hz
                      ? FM.scan_stop_hz - FM.scan_start_hz : 12000000u;
        if (span < 100000u || span > 100000000u) span = 12000000u;
        /* HF down to 500 kHz: a sweep of a shortwave band is a sweep too. */
        const uint32_t floor_hz = 500000u, ceiling_hz = 1766000000u;
        uint64_t lo = center > span / 2 ? center - span / 2 : floor_hz;
        uint64_t hi = lo + span;
        if (lo < floor_hz) { lo = floor_hz; hi = lo + span; }
        if (hi > ceiling_hz) { hi = ceiling_hz; lo = hi - span; }
        FM.scan_start_hz = (uint32_t)lo;
        FM.scan_stop_hz = (uint32_t)hi;
    }
    lakeshark_fm_set_mode(on ? FM_MODE_SCAN : s_fm_live_mode);
    if (on) lakeshark_fm_scan_restart();
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    s_fm_seq_have = false;
}

LS_COLD const char *ls_wf_preset_current(ls_wf_src_t src)
{
    if (src == LS_WF_SRC_LORA) {
        if (s_chip_owned) return "LR CHIP 250k";
        if (s_lr_mode && lr_spec_center()) return s_lr_span_seen_ms ? "LR SPAN 576k" : "LR IQ 125k";
        uint32_t lo = 0, hi = 0;
        ls_wf_source_lora_band_get(&lo, &hi);
        int n = 0;
        const wf_band_t *t = band_table(LS_WF_SRC_LORA, &n);
        for (int i = 0; i < n; i++)
            if (t[i].lo_hz == lo && t[i].hi_hz == hi)
                return t[i].name;
        snprintf(s_pre_label, sizeof(s_pre_label), "%.0f-%.0f",
                 lo / 1e6, hi / 1e6);
        return s_pre_label;
    }
    if (src == LS_WF_SRC_FM) {
        /* Listening, the face names the band the dial is in. It used to
           name the sweep's range whatever the dial did, and the range starts
           on VHF land, so a receiver on 103.3 MHz said "VHF land". The range
           still wins where it holds the dial (VHF land and marine overlap),
           so it agrees with what BAND last chose. */
        if (FM.mode != FM_MODE_SCAN) {
            const char *at = NULL;
            for (int i = 0; i < FM_BAND_N; i++) {
                if (FM.freq_hz < FM_BANDS[i].lo_hz || FM.freq_hz > FM_BANDS[i].hi_hz) continue;
                if (FM_BANDS[i].lo_hz == FM.scan_start_hz && FM_BANDS[i].hi_hz == FM.scan_stop_hz)
                    return FM_BANDS[i].name;
                if (!at) at = FM_BANDS[i].name;
            }
            return at ? at : "no band";
        }
        /* Sweeping, it is the span being swept. */
        for (int i = 0; i < FM_BAND_N; i++)
            if (FM_BANDS[i].lo_hz == FM.scan_start_hz &&
                FM_BANDS[i].hi_hz == FM.scan_stop_hz)
                return FM_BANDS[i].name;
        snprintf(s_pre_label, sizeof(s_pre_label), "%.0f-%.0f",
                 FM.scan_start_hz / 1e6, FM.scan_stop_hz / 1e6);
        return s_pre_label;
    }
    if (src == LS_WF_SRC_P25) {
        const p25_program_t *pg = p25_program_session();
        if (!pg || !pg->active_valid || !pg->active.control_count)
            return "no profile";
        const uint8_t k = pg->selected_control < pg->active.control_count
                        ? pg->selected_control : 0;
        snprintf(s_pre_label, sizeof(s_pre_label), "%.4f",
                 (double)pg->active.control_channels[k] / 1e6);
        return s_pre_label;
    }
    return "-";
}

const char *ls_wf_source_blocked(ls_wf_src_t src)
{
    if (src == LS_WF_SRC_LORA && ls_field_owned()) return "LoRa Labs is returning the radio";
    if (src == LS_WF_SRC_LORA && !ls_lora_present() && !(wf_caps() & LS_LORA_CAP_LORA) && !ls_wf_source_w16())
        return "no LoRa radio on this board";
    return NULL;
}

LS_COLD bool ls_wf_source_start(ls_wf_src_t src)
{
    if (ls_wf_source_blocked(src)) return false;

    switch (src) {
    case LS_WF_SRC_P25:
        /* Through the same claim the P25 screen makes, so the receiver is
           started once and by one route. */
        ls_tui_radio_want("P25");
        break;
    case LS_WF_SRC_FM:
        ls_tui_radio_want("FM");
        break;
    case LS_WF_SRC_LORA:
        s_chip_failed_hz = 0;  /* Retry on the next pump, even on the same radio. */
        break;
    default:
        break;
    }
    ls_wf_source_select(src);
    return true;
}

/* Ask the module, do not remember its answer. */

static void p25_feed(bool on)
{
    if (p25_spectrum_enabled() == on) return;
    /* Turning the feed off invalidates the generation, so the first
       frame after it comes back is a new measurement even if its sequence
       number happens to match the one before. */
    s_live_owner = LS_WF_OWNER_NONE;
    p25_spectrum_enable(on);
}

static bool p25_running(void)
{
    ls_iq_control_status_t st;
    memset(&st, 0, sizeof(st));
    p25_get_receiver_status(&st);
    return st.receiver_streaming;
}

/* SUB-GHZ BAND's LR I/Q view, drawn against each bin's own floor.

   The LR2021's receive filter shapes its own noise: with nothing on the air
   the 125 kHz row is a hump ~36 dB over its edges, and through the
   waterfall's one window for the whole row that hump was painted solid red.
   Each bin is drawn as dB over the floor it has learned (ls_floor.h), so
   noise is dark wherever the filter put it and only a signal climbs. The
   readout then says dB over the floor rather than dBFS. Only for BAND: FM
   and P25 tap the same rows for their own views. */
static EXT_RAM_BSS_ATTR ls_floor_t s_lr_floor;
static bool s_lr_floor_init;
#define LR_FLOOR_GATE_DB 12.0f   /* over it, a bin's floor holds still */
static void lr_floor_row(ls_wf_feed_t *f, bool restart)
{
    if (!s_lr_floor_init || restart) { ls_floor_init(&s_lr_floor, &LS_FLOOR_IQ); s_lr_floor_init = true; }
    (void)ls_floor_iq_row(&s_lr_floor, s_bins, LS_WF_BINS_MAX, LR_FLOOR_GATE_DB);
    f->floor_db = -LS_FLOOR_IQ_PAD_DB;
    f->top_db = LS_FLOOR_IQ_WINDOW_DB - LS_FLOOR_IQ_PAD_DB;
    f->scaled = true;
    f->over_floor = true;
}

/* The LR2021's own FFT over a whole band (lr_wide.h): each look has the
   receive filter's shape and the edges between looks, so it is drawn over
   each bin's own floor as the I/Q view is. */
static uint32_t s_wide_lo, s_wide_hi;      /* the band the floor was learned on */
static void push_wide(const float *dbm, uint32_t period_ms)
{
    if (s_wide_lo != s_lora_min_hz || s_wide_hi != s_lora_max_hz || !s_lr_floor_init) {
        ls_floor_init(&s_lr_floor, &LS_FLOOR_IQ);
        s_lr_floor_init = true;
        s_wide_lo = s_lora_min_hz; s_wide_hi = s_lora_max_hz;
    }
    (void)ls_floor_update(&s_lr_floor, dbm, LS_WF_BINS_MAX, LR_FLOOR_GATE_DB);
    ls_floor_view(&s_lr_floor, dbm, s_bins, LS_WF_BINS_MAX, LS_FLOOR_IQ_PAD_DB, LS_FLOOR_IQ_WINDOW_DB, 0);
    /* What the view cannot promise, measured: in steps, so it stands still. */
    static char note[48];
    const unsigned gap = (lr20xx_scan_wide_gap_ms() + 9u) / 10u * 10u;
    snprintf(note, sizeof(note), "FFT; bursts under %u ms can be missed", gap);
    const ls_wf_feed_t f = {
        .center_hz = s_lora_min_hz + (s_lora_max_hz - s_lora_min_hz) / 2,
        .span_hz = s_lora_max_hz - s_lora_min_hz,
        .floor_db = -LS_FLOOR_IQ_PAD_DB,
        .top_db = LS_FLOOR_IQ_WINDOW_DB - LS_FLOOR_IQ_PAD_DB,
        .live = true, .scaled = true, .over_floor = true,
        .note = note,
        .period_ms = period_ms,
    };
    ls_wf_push(LS_WF_OWNER_LORA, s_bins, LS_WF_BINS_MAX, &f);
}

static bool push_live(ls_wf_owner_t owner, uint32_t sequence, const ls_wf_feed_t *feed)
{
    if (s_live_owner == owner && s_live_seq == sequence &&
        s_live_center==feed->center_hz && s_live_span==feed->span_hz) return true;
    const bool moved = s_live_owner != owner || s_live_center != feed->center_hz ||
                       s_live_span != feed->span_hz;
    if (s_live_owner != owner || s_live_span != feed->span_hz ||
        (moved && owner==LS_WF_OWNER_P25)) ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    s_live_seq = sequence; s_live_owner = owner;
    s_live_center = feed->center_hz; s_live_span = feed->span_hz;
    ls_wf_claim(owner, owner == LS_WF_OWNER_LORA ? "LR IQ" : owner == LS_WF_OWNER_P25 ? "P25" : "FM");
    ls_wf_feed_t f = *feed;
    if (owner == LS_WF_OWNER_LORA && feed->iq && s_want == LS_WF_SRC_LORA) lr_floor_row(&f, moved);
    ls_wf_push(owner, s_bins, LS_WF_BINS_MAX, &f);
    return true;
}

static bool pump_lr_tap(void);
static bool pump_p25(void)
{
    if (app_uses_lr(LS_RSEL_P25)) {
        p25_feed(false);
        if (!P25.lr_iq_active) {
            lr_spec_enable(false);
            return idle(LS_WF_IDLE_NONE, "LR IQ acquiring");
        }
        return pump_lr_tap();
    }
    p25_feed(true);

    p25_spectrum_snapshot_t snap;
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!p25_spectrum_read(s_bins, LS_WF_BINS_MAX, now, 500, &snap))
        return false;

    ls_wf_feed_t f = {
        .center_hz = snap.center_hz,
        .span_hz   = snap.span_hz,
        .floor_db  = P25_SPECTRUM_FLOOR_DB,
        .top_db    = P25_SPECTRUM_TOP_DB,
        .live      = true,
        .note      = snap.following_voice ? "following voice" : "control",
    };
    return push_live(LS_WF_OWNER_P25, snap.sequence, &f);
}

static bool fm_sweeping(void)
{
    if (FM.mode != FM_MODE_SCAN || FM.scan_bins <= 0) return false;
    ls_iq_control_status_t st;
    memset(&st, 0, sizeof(st));
    fm_get_receiver_status(&st);
    return st.receiver_streaming;
}

static bool fm_running(void)
{
    ls_iq_control_status_t st;
    fm_get_receiver_status(&st);
    return st.receiver_streaming;
}

static bool pump_fm_live(void)
{
    fm_spectrum_enable(true);
    fm_spectrum_snapshot_t snap;
    if (!fm_spectrum_read(s_bins, LS_WF_BINS_MAX,
                          (uint32_t)(esp_timer_get_time() / 1000), &snap))
        return false;
    ls_wf_feed_t feed = {
        .center_hz = snap.center_hz, .span_hz = snap.span_hz,
        .floor_db = FM_SPECTRUM_FLOOR_DB, .top_db = FM_SPECTRUM_TOP_DB,
        .live = true, .note = "live IQ", .period_ms = FM_SPECTRUM_PERIOD_MS,
    };
    return push_live(LS_WF_OWNER_FM, snap.sequence, &feed);
}

static bool pump_fm(void)
{
    if (app_uses_lr(LS_RSEL_FM) || FM.lr_iq_active) {
        fm_spectrum_enable(false);
        return fm_lr_tapping() && pump_lr_tap();
    }
    const bool live = FM.mode != FM_MODE_SCAN;
    if (live != s_fm_was_live) {
        ls_wf_claim(LS_WF_OWNER_NONE, NULL);
        s_live_owner = LS_WF_OWNER_NONE;
        s_fm_seq_have = false;
        s_fm_was_live = live;
    }
    if (live) return fm_running() && pump_fm_live();
    fm_spectrum_enable(false);
    if (!fm_sweeping()) return false;
    int bins = FM.scan_bins;
    if (bins > FM_SCAN_BINS_MAX) bins = FM_SCAN_BINS_MAX;

    ls_wf_claim(LS_WF_OWNER_FM, "FM");

    /* One row per sweep, for the same reason P25 gets one row per
       measurement. FM publishes scan_sweeps, which is the count of completed
       passes, so the row that goes into the history is the pass that
       produced it. */
    /* And the first look only notes where the count stands. What is
       in scan_db at that moment is a sweep from before anyone was watching -
       or from before FM was switched away and back - and a waterfall is a
       record of what was measured while it ran. */
    bool completed = false;
    if (!s_fm_seq_have) {
        s_fm_sweeps   = FM.scan_sweeps;
        s_fm_seq_have = true;
        s_fm_preview_idx = -1;
    } else if (FM.scan_sweeps != s_fm_sweeps) {
        completed = true;
    }
    if (!completed && FM.scan_idx == s_fm_preview_idx) return true;
    s_fm_preview_idx = FM.scan_idx;
    s_fm_sweeps = FM.scan_sweeps;

    /* scan_db is already the 0..1 the widget takes, on
       FM_SCAN_FLOOR_DB..FM_SCAN_TOP_DB - app_fm normalises as it paints.
       Reading it as dBFS is what put every bin at full scale. So this only
       resamples, by MAX as the widget does, and passes the scale on for the
       readout. */
    const int n = bins < LS_WF_BINS_MAX ? bins : LS_WF_BINS_MAX;
    for (int i = 0; i < n; i++) {
        const int lo = i * bins / n;
        int hi = (i + 1) * bins / n;
        if (hi <= lo) hi = lo + 1;
        float peak = 0.0f;
        for (int b = lo; b < hi && b < bins; b++)
            if (FM.scan_db[b] > peak) peak = FM.scan_db[b];
        s_bins[i] = peak > 1.0f ? 1.0f : peak;
    }

    const uint32_t lo_hz = FM.scan_start_hz, hi_hz = FM.scan_stop_hz;
    ls_wf_feed_t f = {
        .center_hz = (hi_hz > lo_hz) ? (lo_hz + (hi_hz - lo_hz) / 2) : FM.freq_hz,
        .span_hz   = (hi_hz > lo_hz) ? (hi_hz - lo_hz) : 0,
        .floor_db  = FM_SCAN_FLOOR_DB,
        .top_db    = FM_SCAN_TOP_DB,
        .live      = true,
        .note      = "sweep",
        .period_ms = FM.scan_sweep_ms,   /**/
    };
    if (completed) ls_wf_push(LS_WF_OWNER_FM, s_bins, n, &f);
    else if (FM.scan_idx > 0) ls_wf_preview(LS_WF_OWNER_FM, s_bins, n, &f);
    return true;
}

const char *ls_wf_source_progress(void)
{
        static char progress[64];
    if (ls_wf_source_get() != LS_WF_SRC_FM || !fm_sweeping() || FM.scan_tunes <= 0)
        return NULL;
    int completed = FM.scan_idx;
    if (completed < 0) completed = 0;
    if (completed > FM.scan_tunes) completed = FM.scan_tunes;
    LS_SNPRINTF(t_ls_wf_source_fm_sweeping_d_d, progress, sizeof(progress), "FM sweeping: %d%% (%d/%d)",
             completed * 100 / FM.scan_tunes, completed, FM.scan_tunes);
    return progress;
}

/* One pass of the sweep per call, which is one row per frame. */

static bool s_lora_held, s_lora_owned;
/* Still one pass per call. What changed is that a row is one pass
   only while the filter covers each bin's slice; on a band too wide for
   that (full range: 26 passes) the driver builds the row a look at a time
   and says when it is complete. In between, the source is working and has
   nothing new to write - the same answer P25 gives between measurements. */

static void lora_stop(void);
void ls_wf_source_lr_span(bool on) { s_lr_span = on; if (!on) lr_span_enable(false); }
bool ls_wf_source_lr_span_get(void) { return s_lr_span; }
/* The wide span, when asked for and a wide run feeds it. The feed only
   exists on a wide run, so no line within its 500 ms freshness means the
   run is narrow (or starting): the channel view stands in. */
static bool pump_lr_span(uint32_t now)
{
    lr_span_line sl;
    if (!lr_span_read(s_bins, &sl, now)) return false;
    ls_wf_feed_t f = {
        .center_hz = sl.lo_hz, .span_hz = sl.span_hz,
        .floor_db = -100, .top_db = 0, .live = true,
        .note = sl.gap ? "IQ gap" : "wide span", .period_ms = LR_SPEC_PERIOD_MS,
        .iq = true, .gap = sl.gap, .mark_hz = sl.channel_hz,
    };
    return push_live(LS_WF_OWNER_LORA, sl.sequence, &f);
}
static bool pump_lr_line(void)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    lr_span_enable(s_lr_span);
    if (s_lr_span && pump_lr_span(now)) { s_lr_span_seen_ms = now ? now : 1; return true; }
    /* A hop restarts the span's rows; hold the span picture through it
       instead of flashing the channel view for a row. */
    if (s_lr_span && s_lr_span_seen_ms && (uint32_t)(now - s_lr_span_seen_ms) < 1000)
        return idle(LS_WF_IDLE_WAITING, "Waiting for LR span");
    s_lr_span_seen_ms = 0;
    lr_spec_line snap;
    if (!lr_spec_read(s_bins, &snap, now))
        return idle(LS_WF_IDLE_WAITING, "Waiting for LR IQ");
    ls_wf_feed_t f = {
        .center_hz = snap.center_hz, .span_hz = 125000,
        .floor_db = -100, .top_db = 0, .live = true,
        .note = snap.gap ? "IQ gap" : s_lr_span ? "125k: span needs WIDE I/Q" : "live IQ",
        .period_ms = LR_SPEC_PERIOD_MS, .iq = true, .gap = snap.gap,
    };
    return push_live(LS_WF_OWNER_LORA, snap.sequence, &f);
}

static bool pump_lr_tap(void)
{
    s_lr_mode = true;
    if (!lr_spec_enable(true)) return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_iq_memory_unavailable, "LR IQ memory unavailable"));
    return pump_lr_line();
}

static bool lora_hold(void)
{
    /* P25 or ADS-B left listening on the chip gives it up when asked below. */
    if (ls_lora_fsk_active() && !ls_mesh_radio_bg())
        return idle(LS_WF_IDLE_BUSY, LS_TEXT(t_ls_wf_source_lora_busy_stop_fsk, "LoRa busy: stop FSK receiver"));
    if (!ls_lora_present() && !(wf_caps() & LS_LORA_CAP_LORA)) return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_no_lora_radio_on, "No LoRa radio on this board"));

    if (ls_field_owned()) return idle(LS_WF_IDLE_BUSY, LS_TEXT(t_ls_wf_source_lora_busy_stop_labs, "LoRa busy: stop Labs DIRECT"));
    if (!s_lora_held && ls_lora_scanning())
        return idle(LS_WF_IDLE_BUSY, LS_TEXT(t_ls_wf_source_lora_busy_another_scan, "LoRa busy: another scan"));
    /* Asked again on every pump until held: a request refused once (the mesh
       blocked while it starts) is not registered, and asking only the first
       time left the view on "Waiting for mesh release" for good. Repeating
       it only polls this task's lease. */
    s_dbg_hold_asks++;
    if (!ls_mesh_radio_held()) {
        if (ls_mesh_radio_hold(true)) s_dbg_hold_ok++;
        s_lora_held = true;
        if (!ls_mesh_radio_held())
            return idle(LS_WF_IDLE_STARTING, LS_TEXT(t_ls_wf_source_waiting_for_mesh_release, "Waiting for mesh release"));
    }
    return true;
}

/* A row of chip FFTs averaged in linear power across two adjacent hops. */
static bool pump_chip_line(void)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    lr_spec_line snap;
    if (!lr_chip_wf_read(s_bins, &snap, now)) return idle(LS_WF_IDLE_WAITING, "Waiting for LR chip");
    ls_wf_feed_t f = {
        .center_hz = snap.center_hz, .span_hz = LR_CHIP_WF_SPAN_HZ,
        .floor_db = -100, .top_db = 0, .live = true, .note = "on-chip FFT",
        .period_ms = LR_CHIP_WF_HOP_MS, .iq = true,
    };
    return push_live(LS_WF_OWNER_LORA, snap.sequence, &f);
}
/* The waterfall's LR session has no consumer: this tag tells it apart from
   RF SURVEY's, and lora_stop ends only its own (lr_wf_stop_if), never FM's,
   P25's or an app's after a refused restart. */
static const char s_wf_lr_tag;
#define WF_LR_TAG ((void *)&s_wf_lr_tag)

static void chip_stop(void)
{
    if (s_chip_owned) { lr_chip_wf_stop(); s_chip_owned = false; }
}

static bool lr_decoder_active(void)
{
    return lr_spec_center() || FM.lr_iq_active || P25.lr_iq_active;
}

static bool pump_lora_iq(uint32_t hz)
{
    s_lr_mode = true;
    /* A decoder may have started since the marker was tapped. Drop only
       our chip session and let the tap or wait path below handle it. */
    if (s_chip_owned && lr_decoder_active()) chip_stop();
    /* On the same frequency start returns the completed worker's error.
       Give back the lease before waiting for the user. A redraw must not
       restart a failed upload or silently change the span to host I/Q. */
    if (s_chip_owned) {
        esp_err_t err = lr_chip_wf_start(hz);
        if (err == ESP_OK) return pump_chip_line();
        if (err == ESP_ERR_INVALID_CRC || err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_TIMEOUT) {
            lora_stop();
            s_chip_failed_hz = hz;
        } else {
            chip_stop();
            s_chip_off = true;
        }
    }
    if (s_chip_failed_hz && s_chip_failed_hz == hz && !lr_decoder_active())
        return idle(LS_WF_IDLE_CHIP_FAILED, "Radio program did not respond");
    s_chip_failed_hz = 0;
    if (!lr_spec_enable(true)) return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_iq_memory_unavailable, "LR IQ memory unavailable"));
    /* An existing decoder owns capture and tuning. Only tap its checked blocks. */
    if (lr_spec_center() && !s_lr_owned) return pump_lr_line();
    /* Ours already: the capture holds the chip's SPI lock for its whole
       session, so asking the chip anything here (lora_hold's FSK check)
       would wait on this very stream forever. Same frequency is a no-op;
       a new one restarts the session without touching the chip first. */
    if (s_lr_owned) {
        if (lr_wf_start_consumer(hz, NULL, WF_LR_TAG) != ESP_OK) { lora_stop(); return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_iq_session_failed, "LR IQ session failed")); }
        return pump_lr_line();
    }
    if ((P25.lr_iq_active || FM.lr_iq_active) && !s_lr_owned)
        return idle(LS_WF_IDLE_WAITING, "Waiting for LR IQ");
    if (!ls_lora_rx_range_ok(wf_caps(), hz, hz)) {
        lora_stop(); return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_tunes_84_2740, "LR tunes 84-2740 MHz"));
    }
    if (s_want == LS_WF_SRC_FM && FM.mode == FM_MODE_LISTEN && lr_only() && !s_lr_owned)
        return idle(LS_WF_IDLE_WAITING, LS_TEXT(t_ls_wf_source_waiting_for_fm_lr, "Waiting for FM LR IQ"));
    if (!lora_hold()) return false;
    if (ls_wf_source_lr_chip_get() && !s_lr_span) {
        if (lr_chip_wf_start(hz) == ESP_OK) { s_chip_owned = true; return pump_chip_line(); }
        s_chip_off = true;
    }
    if (rx_lr_bind) rx_lr_bind(RX_FALLS,true);
    if (lr_wf_start_consumer(hz, NULL, WF_LR_TAG) != ESP_OK) {
        if (rx_lr_bind) rx_lr_bind(RX_FALLS,false);
        return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_iq_session_failed, "LR IQ session failed"));
    }
    s_lr_owned = true;
    return pump_lr_line();
}

/* The window a swept row is drawn through: seeded by the first, then moved an
   eighth of the way by each (see s_lora_floor_db). Scales the row to 0..1. */
static void swept_scale(const float *db, int n)
{
    float lo = db[0], hi = db[0];
    for (int i = 1; i < n; i++) {
        if (db[i] < lo) lo = db[i];
        if (db[i] > hi) hi = db[i];
    }
    lo -= 4.0f;
    if (hi - lo < 26.0f) hi = lo + 26.0f;
    if (!s_lora_window_seeded) { s_lora_window_seeded = true; s_lora_floor_db = lo; s_lora_top_db = hi; }
    else { s_lora_floor_db += (lo - s_lora_floor_db) / 8.0f; s_lora_top_db += (hi - s_lora_top_db) / 8.0f; }
    for (int i = 0; i < n; i++) {
        const float v = (db[i] - s_lora_floor_db) / (s_lora_top_db - s_lora_floor_db);
        s_bins[i] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
}

#if LS_HAS_SLIDES || LS_W16_HOST
static uint32_t s_w16_serial;
static bool pump_w16(void)
{
    s_lr_mode = false;
    s_w16_on = true;
    if (!s_lora_band_set) { s_lora_min_hz = W16_BANDS[0].lo_hz; s_lora_max_hz = W16_BANDS[0].hi_hz; }
    switch (ls_w16_spec_ask(s_lora_min_hz, s_lora_max_hz)) {
    case W16_SPEC_WAIT_TV:   return idle(LS_WF_IDLE_BUSY, "LAKE TV has the W16");
    case W16_SPEC_NO_ANSWER: return idle(LS_WF_IDLE_FAILED, "The W16 does not answer");
    case W16_SPEC_NO_W16:    return idle(LS_WF_IDLE_FAILED, "The W16 was unplugged");
    case W16_SPEC_OFF:       return idle(LS_WF_IDLE_FAILED, "Not a span the W16 takes");
    default: break;
    }
    ls_wf_claim(LS_WF_OWNER_LORA, "W16");
    static EXT_RAM_BSS_ATTR w16_spec_row_t row;
    if (!ls_w16_spec_read(&row, s_w16_serial) || row.lo_hz != s_lora_min_hz || row.hi_hz != s_lora_max_hz) {
        if (s_w16_serial) return true;          /* between two passes */
        static char first[24];
        snprintf(first, sizeof(first), "first pass, %lu s", (unsigned long)(w16_spec_pass_ms(s_lora_max_hz - s_lora_min_hz) + 999) / 1000);
        return idle(LS_WF_IDLE_STARTING, first);
    }
    s_w16_serial = row.serial;
    static EXT_RAM_BSS_ATTR float db[W16_SPEC_BINS];
    for (int i = 0; i < W16_SPEC_BINS; i++) db[i] = row.db[i];
    swept_scale(db, W16_SPEC_BINS);
    const ls_wf_feed_t f = {
        .center_hz = row.lo_hz + (row.hi_hz - row.lo_hz) / 2, .span_hz = row.hi_hz - row.lo_hz,
        .floor_db = s_lora_floor_db, .top_db = s_lora_top_db, .mark_hz = row.lo_hz + (row.hi_hz-row.lo_hz)/2, .live = true, .note = "swept by the W16",
        .period_ms = row.pass_ms ? row.pass_ms : 1000, .scaled = true, .full_scale = true,
    };
    ls_wf_push(LS_WF_OWNER_LORA, s_bins, W16_SPEC_BINS, &f);
    return true;
}
#endif

static bool pump_lora(void)
{
#if LS_HAS_SLIDES || LS_W16_HOST
    if (ls_wf_source_w16()) return pump_w16();
#endif
    uint32_t hz = 0, span = 125000;
    const ls_lora_cfg_t *cfg = ls_lora_cfg();
    if (s_want == LS_WF_SRC_FM) {
        hz = FM.freq_hz;
        if (FM.mode == FM_MODE_SCAN && FM.scan_stop_hz > FM.scan_start_hz) {
            span = FM.scan_stop_hz - FM.scan_start_hz;
            s_lora_min_hz = FM.scan_start_hz; s_lora_max_hz = FM.scan_stop_hz;
        }
    } else if (s_want == LS_WF_SRC_P25) hz = s_tune_freq_hz;
    else if (s_view_hz) hz = s_view_hz;
    else if (s_lora_band_set || !cfg) {
        span = s_lora_max_hz - s_lora_min_hz;
        hz = s_lora_min_hz + span / 2;
    } else if (cfg) hz = cfg->freq_hz;
    ls_rsel_hw_t hw; ls_rsel_hw(&hw);
    if (lr_spec_center() && !s_lr_owned) return pump_lora_iq(lr_spec_center());
    const bool iq = hw.lora_lr20xx && span <= 125000;
    if (iq != s_lr_mode) { lora_stop(); ls_wf_claim(LS_WF_OWNER_NONE, NULL); }
    if (iq) return pump_lora_iq(hz);
    s_chip_failed_hz = 0;
    s_lr_mode = false; lr_spec_enable(false); lr_span_enable(false);
    if (hw.lora_lr20xx && !ls_lora_rx_range_ok(wf_caps(), s_lora_min_hz, s_lora_max_hz))
        return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_sweeps_104_1500, "LR sweeps 104-1500 or 1500-2740 MHz"));
    /* A live I/Q capture (FM, P25, an app) holds the chip's SPI lock for its
       whole run, and the sweep start below would wait on it on the UI task
       for as long as it lasts. Wait for it to end instead. */
    if (hw.lora_lr20xx && lr20xx_stream_source2_active())
        return idle(LS_WF_IDLE_BUSY, "LoRa busy: I/Q stream");
    if (!lora_hold()) return false;
    /* A band the chip can take whole is; any other it sweeps. */
    lr20xx_scan_wide(true);
    if (ls_lora_scan_begin(s_lora_min_hz, s_lora_max_hz) != ESP_OK)
        return idle(ls_lora_scanning() ? LS_WF_IDLE_BUSY : LS_WF_IDLE_FAILED,
                    ls_lora_scanning() ? "LoRa busy: another scan" : "LoRa scan failed; retry RADIO");
    s_lora_owned = true;

    const bool wide = lr20xx_scan_is_wide();
    const int n = wide ? LS_WF_BINS_MAX : LS_LORA_SCAN_BINS;
    static EXT_RAM_BSS_ATTR float dbm[LS_WF_BINS_MAX];
    _Static_assert(LS_LORA_SCAN_BINS <= LS_WF_BINS_MAX, "a swept row fits");
    if (!s_lora_row_t0) s_lora_row_t0 = esp_timer_get_time();
    bool row_done = false;
    const int got = ls_lora_scan_pass(dbm, n, &row_done);
    if (got <= 0) return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lora_scan_read_failed, "LoRa scan read failed"));

    /* Claimed on the first pass, so a row that takes 26 of them is 26 frames
       of "waiting for the receiver" and not of "no receiver". */
    ls_wf_claim(LS_WF_OWNER_LORA, wide ? "LR FFT" : "LR SWEEP");
    if (!row_done) return true;

    /* How long this row took, passes and frames between them
       included, so the stall notice knows what late means for this band. */
    const uint32_t period_ms =
        (uint32_t)((esp_timer_get_time() - s_lora_row_t0) / 1000);
    s_lora_row_t0 = 0;
    s_dbg_row_ms = period_ms;
    /* One picture can contain several full passes over the band. Count
       them before display averaging, decimation or HOLD discards a row. */
    s_visits += wide ? lr20xx_scan_wide_passes() : 1;
    s_visit_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (wide) { push_wide(dbm, period_ms); return true; }

    /* The SX1262 reports RSSI in half decibels, so a thirteen dB band is
       about twenty-six distinct values: a window much narrower than 26 dB
       posterises, and two dB under the weakest bin keeps it visible. */
    swept_scale(dbm, got);

    ls_wf_feed_t f = {
        .center_hz = s_lora_min_hz + (s_lora_max_hz - s_lora_min_hz) / 2,
        .span_hz   = s_lora_max_hz - s_lora_min_hz,
        .floor_db  = s_lora_floor_db,
        .top_db    = s_lora_top_db,
        .live      = true,
        .note      = "swept",
        .period_ms = period_ms,
        .scaled    = true,
    };
    ls_wf_push(LS_WF_OWNER_LORA, s_bins, got, &f);
    return true;
}

static void lora_stop(void)
{
#if LS_HAS_SLIDES || LS_W16_HOST
    if (s_w16_on) { s_w16_on = false; s_w16_serial = 0; ls_w16_spec_stop(); }
#endif
    if (s_lora_held) s_dbg_stops++;
    chip_stop();
    if (s_lr_owned) { lr_wf_stop_if(NULL, WF_LR_TAG); if (rx_lr_bind) rx_lr_bind(RX_FALLS,false); s_lr_owned = false; }
    if (s_live_owner == LS_WF_OWNER_LORA) s_live_owner = LS_WF_OWNER_NONE;
    if (s_lora_owned && ls_lora_scanning()) ls_lora_scan_end();
    lr20xx_scan_wide(false);
    s_wide_lo = s_wide_hi = 0;
    if (s_lora_held) {
        ls_mesh_radio_hold(false);
        s_lora_held = false;
    }
    s_lora_owned = false;
    s_lora_row_t0 = 0;
}

void ls_wf_source_w16_use(bool on)
{
#if LS_HAS_SLIDES || LS_W16_HOST
    if (s_w16_use == on) return;
    lora_stop();
    s_lora_band_set = false;         /* the two take different spans */
    s_w16_use = on;
#else
    (void)on;
#endif
}

extern bool ls_scr_labs_tune_marker(uint32_t hz);

static bool tune_refused(const char *reason)
{
    ls_wf_tune_reason(reason);
    return false;
}

static bool fm_marker(uint32_t hz)
{
    ls_iq_control_status_t status; fm_get_receiver_status(&status);
    if (!FM.lr_iq_active && !status.receiver_streaming)
        return tune_refused(LS_TEXT(t_ls_wf_source_receiver_not_running, "receiver not running"));
    scan_engine_stop();
    /* The picture snapped the mark to the receiver step at tap time. */
    const bool locked = lakeshark_fm_frequency_locked();
    lakeshark_fm_frequency_lock(false);
    bool ok = lakeshark_fm_set_freq(hz);
    if (FM.mode == FM_MODE_SCAN && ok) ls_wf_fm_sweep(false);
    lakeshark_fm_frequency_lock(ok || locked);
    return ok || tune_refused(LS_TEXT(t_ls_wf_source_receiver_refused_tune, "receiver refused tune"));
}

/* FM's live view zooms from its own IQ; the sweep and the LR2021's tap do not. */
static bool fm_zoomable(void)
{
    return FM.mode != FM_MODE_SCAN && !app_uses_lr(LS_RSEL_FM) && !FM.lr_iq_active;
}
bool ls_wf_source_pan(ls_wf_owner_t owner,uint32_t dial,int offset,bool moving)
{
    if (owner==LS_WF_OWNER_FM || (owner==LS_WF_OWNER_LORA && FM.lr_iq_active))
        return fm_pan_request(dial,offset,moving);
    if (owner!=LS_WF_OWNER_LORA || (!s_lr_owned && !s_chip_owned) || s_lr_span) return false;
    static uint32_t last;
    const uint32_t now=esp_timer_get_time()/1000, hz=(uint32_t)((int64_t)dial+offset);
    if ((!moving || now-last>=210) && hz!=s_view_hz && ls_lora_rx_range_ok(ls_lora_caps(),hz,hz)) {
        s_view_hz=hz;
        last=now;
    }
    return true;
}

static bool zoom_source(ls_wf_owner_t owner, unsigned factor, uint32_t hz)
{
    if (owner != LS_WF_OWNER_FM) return false;
    if (factor > 1 && !fm_zoomable()) return false;
    return fm_spectrum_zoom(factor, hz);
}

static bool tune_marker(ls_wf_owner_t owner,uint32_t hz)
{
    if(owner==LS_WF_OWNER_P25) {
        ls_iq_control_status_t status;p25_get_receiver_status(&status);
        if(!p25_running()||!status.receiver_streaming||hz<24000000||hz>1766000000)return false;
        scan_engine_stop();lakeshark_p25_set_freq(hz);return true;
    }
    if(owner==LS_WF_OWNER_FM) {
        /* Below 24 MHz the RTL takes HF by direct sampling or the V4's
           upconverter; the receiver refuses what its dongle cannot reach. */
        if(hz<LS_HF_MIN_HZ||hz>1766000000)
            return tune_refused("outside 0.5-1766 MHz");
        return fm_marker(hz);
    }
    if(owner==LS_WF_OWNER_LORA) {
#if LS_HAS_SLIDES || LS_W16_HOST
        if (ls_wf_source_w16()) {
            /* The W16 surveys a span. Its next complete pass is the readback. */
            const uint32_t half = (s_lora_max_hz - s_lora_min_hz) / 2;
            if (!half || hz < half + W16_SPEC_MIN_HZ || hz > UINT32_MAX - half)
                return tune_refused("outside W16 range");
            ls_wf_source_lora_band(hz-half, hz+half);
            s_w16_serial = 0;
            ls_wf_claim(LS_WF_OWNER_NONE, NULL);
            return true;
        }
#endif
        if (s_lr_mode) {
            /* Decoder-owned sessions keep their own tuner; never hand them to Labs. */
            if (!ls_lora_rx_range_ok(wf_caps(), hz, hz) ||
                (s_chip_owned && !ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz)))
                return tune_refused(hz < LS_LORA_RX_EXT_MIN_HZ ? "below LR2021 range (84 MHz)" : "outside LR2021 range");
            if (FM.lr_iq_active && ls_wf_source_get() == LS_WF_SRC_FM)
                return fm_marker(hz);
            if (s_chip_owned) {
                if (lr_decoder_active()) return false;
                s_view_hz = hz;    /* pump_lora_iq restarts our on-chip session */
                return true;
            }
            if (!s_lr_owned) return false;
            if (s_want == LS_WF_SRC_FM) return fm_marker(hz);
            if (s_want == LS_WF_SRC_P25) lakeshark_p25_set_freq(hz);
            else s_view_hz = hz;
            return true;
        }
        if (!ls_lora_present() || !ls_lora_packet_rx_hz_ok(ls_lora_caps(), hz) ||
            (hz > 959000000u && hz < 1900000000u)) return false;
        return ls_scr_labs_tune_marker(hz);
    }
    return false;
}

void ls_wf_source_pump(void)
{
    if (ls_wf_source_close_pending()) {
        ls_wf_set_tuner(NULL);
        idle(LS_WF_IDLE_WAITING,"Receiver closing");
        return;
    }
    s_dbg_pumps++;
    s_idle = LS_WF_IDLE_WAITING;
    s_idle_reason = "Waiting for first row";
    ls_wf_set_zoomer(zoom_source);
    if (fm_spectrum_zoom_factor() > 1 && (ls_wf_source_get() != LS_WF_SRC_FM || !fm_zoomable())) {
        (void)fm_spectrum_zoom(1, 0);
        ls_wf_zoom_drop();
    }
    ls_wf_src_t use = ls_wf_source_get();

    if (use != LS_WF_SRC_P25)  p25_feed(false);
    if (use != LS_WF_SRC_FM) fm_spectrum_enable(false);
    /* And gives the radio back, which matters more than turning a
       feed off: a mesh left parked is a node that has stopped answering. */
    if (use != LS_WF_SRC_LORA) {
        const bool lr_app = (use == LS_WF_SRC_P25 && app_uses_lr(LS_RSEL_P25) && P25.lr_iq_active) ||
                            (use == LS_WF_SRC_FM && fm_lr_tapping());
        if (!lr_app) { lr_spec_enable(false); lr_span_enable(false); }
        /* Only when something is held: with nothing held lora_stop only forgets
           the live owner, and a decoder's tap that is down for a restart would
           then clear the picture when its next row arrived. */
        if (s_lr_owned || s_chip_owned || s_lora_held || s_lora_owned || ls_wf_source_w16()) lora_stop();
        /* Decoder taps do not own field DIRECT. */
    }

    bool ok = false;
    switch (use) {
    case LS_WF_SRC_P25:  ok = pump_p25();  break;
    case LS_WF_SRC_FM:   ok = pump_fm();   break;
    case LS_WF_SRC_LORA: ok = pump_lora(); break;
    default: idle(LS_WF_IDLE_NONE, LS_TEXT(t_ls_wf_source_no_receiver_selected, "No receiver selected")); break;
    }
    const uint32_t marker = ls_wf_marker_hz();
    const bool packet_band = marker ? ls_lora_packet_rx_hz_ok(ls_lora_caps(), marker) &&
                                      (marker <= 959000000u || marker >= 1900000000u) :
                             s_lora_min_hz <= 959000000u ||
                             (s_lora_max_hz >= 1900000000u &&
                              ls_lora_packet_rx_hz_ok(ls_lora_caps(), s_lora_max_hz));
    ls_wf_set_tuner(use == LS_WF_SRC_LORA && !ls_wf_source_w16() && !s_lr_mode && !packet_band
                    ? NULL : tune_marker);
    if ((use == LS_WF_SRC_FM && !fm_running() && !FM.lr_iq_active) ||
        (use == LS_WF_SRC_P25 && !p25_running() && !P25.lr_iq_active))
        idle(LS_WF_IDLE_STARTING, LS_TEXT(t_ls_wf_source_waiting_for_receiver_startup, "Waiting for receiver startup"));
    s_active = ok ? use : LS_WF_SRC_AUTO;
    if (ok && (use == LS_WF_SRC_FM || use == LS_WF_SRC_P25)) {
        s_last_src = use;
        s_last_src_ms = (uint32_t)(esp_timer_get_time() / 1000);
    }
}

bool ls_wf_source_yield_lr_sweep(void)
{
    if (s_lr_owned || FM.lr_iq_active || P25.lr_iq_active || ls_wf_source_close_pending()) return false;
    lora_stop();
    return true;
}

void ls_wf_source_release(void)
{
    s_chip_failed_hz = 0;
    s_view_hz = 0; s_lr_mode = false; s_lr_span_seen_ms = 0;
    s_last_src = LS_WF_SRC_AUTO;
    lr_spec_enable(false); lr_span_enable(false);
    /* No field DIRECT ownership was acquired here. */
    fm_spectrum_enable(false);
    s_live_owner = LS_WF_OWNER_NONE;
    p25_feed(false);
#ifdef ESP_PLATFORM
    if (s_chip_owned || s_lr_owned) {
        const unsigned close = (s_chip_owned ? CLOSE_CHIP : 0) | (s_lr_owned ? CLOSE_IQ : 0) |
                               (s_lora_held ? CLOSE_MESH : 0);
        s_chip_owned = s_lr_owned = s_lora_held = false;
        if (close & CLOSE_MESH) s_close_task = xTaskGetCurrentTaskHandle();
        atomic_fetch_or(&s_close,close);
        if (ls_tui_radio_wake) ls_tui_radio_wake();
    }
#endif
    lora_stop();
    s_fm_seq_have = false;
    s_active = LS_WF_SRC_AUTO;
}

bool ls_wf_source_finish_close(void)
{
#ifdef ESP_PLATFORM
    const unsigned close = atomic_load(&s_close);
    if ((close & CLOSE_CHIP) && lr_chip_wf_try_stop && !lr_chip_wf_try_stop()) return true;
    if (close & CLOSE_IQ) {
        lr_wf_stop_if(NULL,WF_LR_TAG);
        if (rx_lr_bind) rx_lr_bind(RX_FALLS,false);
    }
    if (close & CLOSE_MESH) ls_mesh_radio_hold_end(s_close_task);
    if (close) atomic_fetch_and(&s_close,~close);
#endif
    return ls_wf_source_close_pending();
}

bool ls_wf_owns_iq(void) { return s_lr_owned; }
