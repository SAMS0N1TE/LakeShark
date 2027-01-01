/* See ls_wf_source.h. The glue between a receiver and the widget. */
#include "radio/rx_gain.h"
#pragma weak rx_lr_bind
#include "ls_wf_source.h"
#include "ls_radio_borrow.h"
#include "radio_endpoint.h"
#include "ls_field.h"
#include "ls_radio_select.h"
#include "lr_iq_spectrum.h"
#include "ls_floor.h"
#include "lr_wf_session.h"
#include "lr_chip_wf.h"
#include "ls_lora_lr20xx.h"
#include "../../lakeshark/board/lr_wide.h"
#include "scan_engine.h"
#ifndef ESP_PLATFORM
#include "../../lakeshark/radio/lr_chip_wf.c"      /* host builds: on this task */
#endif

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
#include "settings.h"

static ls_wf_src_t s_want = LS_WF_SRC_AUTO;
static ls_wf_src_t s_active;
static bool s_lr_mode, s_lr_owned, s_lora_band_set;
/* LR WIDE SPAN view asked for; when a span row last showed (0: not now). */
static bool s_lr_span;
static uint32_t s_lr_span_seen_ms;
static uint32_t s_live_seq, s_live_center, s_live_span, s_view_hz;
static ls_wf_owner_t s_live_owner;
/* The LoRa radio's own picture, live or swept (lr_chip_wf.h): whether it is
   ours, the row last shown, and why it stopped if it did. */
static bool s_chip_owned, s_chip_off;
static uint32_t s_chip_seen;
static const char *s_scan_why;
static int64_t s_scan_why_at;
/* ZOOM asks the radio for less of the band: which part. 1 is all of it. */
static uint8_t s_lr_zoom = 1;
static uint32_t s_lr_zoom_hz;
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
static float s_sx_ground;              /* the SX1262's own noise in a bin, for `wf` */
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
void ls_wf_source_lr_chip(bool on) { s_chip_off = !on; s_scan_why = NULL; }
/* Whether the LR2021 can compute the picture itself, as far as is known. */
bool ls_wf_source_lr_chip_get(void) { return !s_chip_off && lr20xx_scan_fft_ok(); }
/* What each radio is asked to show, [LS_WF_VIEW_LIVE] and [LS_WF_VIEW_SWEEP]
   kept side by side so that going to one and back finds the other. */
#pragma weak settings_get_wf_view
#pragma weak settings_set_wf_view
typedef struct { bool set; uint8_t view; uint32_t lo[2], hi[2]; } view_t;
static EXT_RAM_BSS_ATTR view_t s_views[LS_WF_SRC__COUNT];
_Static_assert(2 * (LS_WF_SRC__COUNT - 1) <= SETTINGS_WF_VIEWS, "a slot for each radio's two views");
static bool s_views_loaded, s_app_view;
static unsigned s_views_dirty;             /* a bit for each radio */
static int64_t s_views_at;
#define VIEW_SAVE_US 1500000

static view_t *view_of(ls_wf_src_t src)
{
    if (!s_views_loaded) {
        s_views_loaded = true;
        /* Bit 63 the sweeping one is up, bit 62 valid, then lo and hi in 2 Hz. */
        for (int i = LS_WF_SRC_P25; settings_get_wf_view && i < LS_WF_SRC__COUNT; i++)
            for (int k = 0; k < 2; k++) {
                const uint64_t v = settings_get_wf_view(2 * (i - 1) + k);
                const uint32_t lo = (uint32_t)(v >> 31 & 0x7FFFFFFFu) * 2u, hi = (uint32_t)(v & 0x7FFFFFFFu) * 2u;
                if (!(v >> 62 & 1) || hi <= lo) continue;
                s_views[i].lo[k] = lo; s_views[i].hi[k] = hi;
                s_views[i].set = true;
                if (k == LS_WF_VIEW_LIVE) s_views[i].view = v >> 63 ? LS_WF_VIEW_SWEEP : LS_WF_VIEW_LIVE;
                else if (!s_views[i].hi[0]) s_views[i].view = LS_WF_VIEW_SWEEP;
            }
    }
    return &s_views[src < LS_WF_SRC__COUNT ? src : LS_WF_SRC_AUTO];
}
static void view_keep(ls_wf_src_t src, ls_wf_view_t view, uint32_t lo, uint32_t hi)
{
    view_t *v = view_of(src);
    if (v->set && v->view == view && v->lo[view] == lo && v->hi[view] == hi) return;
    v->set = true; v->view = view; v->lo[view] = lo; v->hi[view] = hi;
    s_views_dirty |= 1u << src;
    s_views_at = esp_timer_get_time();
}
/* Once the picture has stood still for a moment, or on the way out: a drag
   is one write. The settings queue does it, so any stack may be here. */
static void views_save(bool now)
{
    if (!s_views_dirty || (!now && esp_timer_get_time() - s_views_at < VIEW_SAVE_US)) return;
    for (int i = LS_WF_SRC_P25; settings_set_wf_view && i < LS_WF_SRC__COUNT; i++) {
        if (!(s_views_dirty >> i & 1)) continue;
        for (int k = 0; k < 2; k++)
            if (s_views[i].hi[k])
                settings_set_wf_view(2 * (i - 1) + k, (uint64_t)(s_views[i].view == LS_WF_VIEW_SWEEP) << 63 |
                                     1ull << 62 | (uint64_t)(s_views[i].lo[k] / 2u) << 31 | s_views[i].hi[k] / 2u);
    }
    s_views_dirty = 0;
}
void ls_wf_source_view(uint32_t hz) { s_view_hz = hz; s_app_view = hz != 0; }

static const ls_wf_c6_ops_t *s_c6;
static bool s_c6_on;
static void c6_stop(void)
{
    if (s_c6_on && s_c6) s_c6->stop();
    s_c6_on = false;
}
void ls_wf_source_c6_register(const ls_wf_c6_ops_t *ops)
{
    if (ops == s_c6) return;
    c6_stop();
    s_c6 = ops;
}
int ls_wf_source_c6_gain(int step) { return s_c6 && s_c6->gain ? s_c6->gain(step) : -1; }

/* FM's dongle at its full rate (ls_wf_rtl_ops_t). `live`: the live view last
   chosen is a wide one; `sweep`: a sweep is up, whatever mode FM is in;
   `parted`: a live view was chosen since, so FM's own SCAN mode is on its way
   out; `on`: FM has let go of the dongle. */
static const ls_wf_rtl_ops_t *s_rtl;
static struct { bool live, sweep, parted, on; } s_wide;
#define FM_OWN_MAX_HZ 300000u
static bool app_uses_lr(ls_rsel_job_t job);
static ls_rsel_radio_t s_borrow_sdr = LS_RSEL_NONE;
void ls_wf_source_sdr(ls_rsel_radio_t radio)
{
    if (radio == LS_RSEL_NONE && s_borrow_sdr != LS_RSEL_NONE) ls_radio_borrow_leave(LS_BORROW_FALLS);
    s_borrow_sdr = radio;
}

static bool wide_can(void)
{
    return s_rtl && (s_borrow_sdr != LS_RSEL_NONE ? s_borrow_sdr == LS_RSEL_SDR_RTL :
                     !FM.lr_iq_active && ls_rsel_effective(LS_RSEL_FM) == LS_RSEL_SDR_RTL);
}
static bool wide_sweeps(void) { return s_wide.sweep || (FM.mode == FM_MODE_SCAN && !(s_rtl && s_wide.parted)); }
static bool wide(void) { return wide_can() && (s_wide.live || wide_sweeps()); }
bool ls_wf_source_wide_sdr(void) { return s_wide.on; }
bool ls_wf_source_sdr_lent(void) { return s_borrow_sdr != LS_RSEL_NONE; }
static void wide_end(ls_wf_src_t next);
void ls_wf_source_listen(void) { s_wide.live = s_wide.sweep = false; s_wide.parted = true; }
void ls_wf_source_rtl_register(const ls_wf_rtl_ops_t *ops)
{
    if (ops == s_rtl) return;
    wide_end(LS_WF_SRC_FM);
    ls_wf_source_listen();
    s_wide.parted = false;
    s_rtl = ops;
}

/* FM's live view: its own narrowing, which the display's ZOOM goes on from,
   and what the receiver takes in whole. */
static unsigned s_fm_base = 1;
static uint32_t s_fm_native = 256000;

/* What the last row was made of, before the display draws it. */
static uint32_t s_det_points, s_det_hz;
static void detail(uint32_t points, uint32_t span_hz)
{
    s_det_points = points;
    s_det_hz = points ? span_hz / points : 0;
}
static bool lr_only(void)
{
    ls_rsel_hw_t hw;
    ls_rsel_hw(&hw);
    return hw.present[LS_RSEL_LORA] && (hw.lora_lr20xx || hw.sx_iq) &&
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
    size_t len = ls_wf_source_format_status(buf, n, s_dbg_stops, s_dbg_row_ms, s_dbg_pumps,
                                            s_dbg_hold_asks, s_dbg_hold_ok, s_idle_reason);
    if (s_sx_ground < 0.0f && len < n) {
        const int more = snprintf(buf + len, n - len, "SXGROUND %.1f dBFS\n", (double)s_sx_ground);
        if (more > 0) len += (size_t)more;
    }
    if (s_rtl && len < n) len += (size_t)s_rtl->status(buf + len, (int)(n - len));
    return len;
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

/* One scratch frame, reused, as wide as the widget will take, so nothing
   here has to know the panel width. */
static EXT_RAM_BSS_ATTR float s_bins[LS_WF_BINS_MAX];
/* The receivers' own spectra, every bin of their transform. Half of them, the
   louder of each two, were blocks two pixels wide on every upright plot. */
#define FFT_BINS 512
_Static_assert(FFT_BINS == FM_SPECTRUM_BINS && FFT_BINS == P25_SPECTRUM_BINS && FFT_BINS == LR_SPEC_BINS &&
               FFT_BINS == LR_SPAN_BINS, "one point to a bin");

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
    s_scan_why = NULL;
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
    case LS_WF_SRC_C6:   return "C6";
    case LS_WF_SRC_LORA: return ls_wf_source_w16() ? "W16" : s_chip_owned && s_lr_mode ? "LR LIVE" : s_lr_mode ? (ls_rsel_sx_iq() ? "SX IQ" : "LR IQ") : "LR SWEEP";
    default:             return "AUTO";
    }
}

static uint32_t s_lora_min_hz = 902000000u;
static uint32_t s_lora_max_hz = 928000000u;
/* When the LoRa row being built began, or 0 when none is. Up here
   because a band change starts the next row over. */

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
    s_lr_zoom = 1; ls_wf_zoom_drop();
    s_app_view = false;
    if (!ls_wf_source_w16()) {
        /* A band no wider than one I/Q stream is a frequency to stay on. */
        const bool live = max_hz - min_hz <= 125000;
        view_keep(LS_WF_SRC_LORA, live ? LS_WF_VIEW_LIVE : LS_WF_VIEW_SWEEP, min_hz, max_hz);
        if (live) return;
    }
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
    { "LF reach",     85000000u, 1499000000u },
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
            s_lora_window_seeded = false;
            return true;
        }
        /* The frequency lock follows, as it does for a typed frequency: a
           locked receiver refuses the tune, so it opens for that long. */
        const bool locked = lakeshark_fm_frequency_locked();
        if (locked) lakeshark_fm_frequency_lock(false);
        if (t[i].lo_hz == t[i].hi_hz) {
            ls_wf_source_listen();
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
    if (wide_can() && (on || FM.mode != FM_MODE_SCAN)) s_wide.sweep = on;
    else {
        s_wide.parted = !on;
        s_wide.sweep = false;
        lakeshark_fm_set_mode(on ? FM_MODE_SCAN : s_fm_live_mode);
        if (on) lakeshark_fm_scan_restart();
    }
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    s_fm_seq_have = false;
}

LS_COLD const char *ls_wf_preset_current(ls_wf_src_t src)
{
    if (src == LS_WF_SRC_LORA) {
        if (s_lr_mode && lr_spec_center()) return s_lr_span_seen_ms ? "LR SPAN 576k" : ls_rsel_sx_iq() ? "SX IQ 125k" : "LR IQ 125k";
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
        if (!wide_sweeps()) {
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
    if (src == LS_WF_SRC_C6) return s_c6 ? NULL : "C6 view not loaded";
    if (src == LS_WF_SRC_LORA && ls_field_owned()) return "LoRa Labs is returning the radio";
    if (src == LS_WF_SRC_LORA && !ls_lora_present() && !(wf_caps() & LS_LORA_CAP_LORA) && !ls_wf_source_w16())
        return "no LoRa radio on this board";
    return NULL;
}

static bool s_c6_failed;
static const char *s_idle_c6;
static void fm_view_back(void);
LS_COLD bool ls_wf_source_start(ls_wf_src_t src)
{
    if (ls_wf_source_blocked(src)) return false;

    switch (src) {
    case LS_WF_SRC_P25:
        /* Through the same claim the P25 screen makes, so the receiver is
           started once and by one route. */
        if (s_borrow_sdr == LS_RSEL_NONE) ls_tui_radio_want("P25");
        break;
    case LS_WF_SRC_FM:
        if (s_borrow_sdr == LS_RSEL_NONE && (!s_wide.on || !wide_can())) ls_tui_radio_want("FM");
        fm_view_back();
        break;
    case LS_WF_SRC_LORA:
        s_scan_why = NULL;     /* Retry on the next pump, even on the same radio. */
        break;
    case LS_WF_SRC_C6:
        s_c6_failed = false;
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
/* What the SX1262's noise alone reads in a bin of the whole 125 kHz; a closer
   look has narrower bins and less noise in each. */
#define SX_NOISE_DB (-59.0f)
/* Its rows average some 24 transforms: the colours can begin just under the
   middle of the noise, as in a sweep. */
#define SX_DARK_DB 1.0f
static void lr_floor_row(ls_wf_feed_t *f, bool restart)
{
    const bool sx = ls_rsel_sx_iq();
    if (!s_lr_floor_init || restart) { ls_floor_init(&s_lr_floor, sx ? &LS_FLOOR_SX : &LS_FLOOR_IQ); s_lr_floor_init = true; }
    if (sx) {
        s_sx_ground = ls_floor_ground(s_bins, FFT_BINS, SX_NOISE_DB + 10.0f * log10f((float)f->span_hz / 125000.0f));
        f->dark = (uint8_t)((LS_FLOOR_IQ_PAD_DB - SX_DARK_DB) / LS_FLOOR_IQ_WINDOW_DB * 255);
    }
    (void)ls_floor_iq_row(&s_lr_floor, s_bins, FFT_BINS, LR_FLOOR_GATE_DB);
    f->floor_db = -LS_FLOOR_IQ_PAD_DB;
    f->top_db = LS_FLOOR_IQ_WINDOW_DB - LS_FLOOR_IQ_PAD_DB;
    f->scaled = true;
    f->over_floor = true;
}

static bool push_live(ls_wf_owner_t owner, uint32_t sequence, const ls_wf_feed_t *feed)
{
    if (s_live_owner == owner && s_live_seq == sequence &&
        s_live_center==feed->center_hz && s_live_span==feed->span_hz) return true;
    const bool moved = s_live_owner != owner || s_live_center != feed->center_hz ||
                       s_live_span != feed->span_hz;
    detail(FFT_BINS, feed->span_hz);
    if (s_live_owner != owner || s_live_span != feed->span_hz ||
        (moved && owner==LS_WF_OWNER_P25)) ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    s_live_seq = sequence; s_live_owner = owner;
    s_live_center = feed->center_hz; s_live_span = feed->span_hz;
    ls_wf_claim(owner, owner == LS_WF_OWNER_LORA ? "LR IQ" : owner == LS_WF_OWNER_P25 ? "P25" : "FM");
    ls_wf_feed_t f = *feed;
    if (owner == LS_WF_OWNER_LORA && feed->iq && s_want == LS_WF_SRC_LORA) lr_floor_row(&f, moved);
    ls_wf_push(owner, s_bins, FFT_BINS, &f);
    return true;
}

static bool pump_lr_tap(void);
static bool pump_p25(void)
{
    if (app_uses_lr(LS_RSEL_P25) && !(P25.lora_rx && !P25.lr_iq_active)) {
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
    if (!p25_spectrum_read(s_bins, FFT_BINS, now, 500, &snap))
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
    if (FM.mode != FM_MODE_SCAN || FM.scan_bins <= 0 || !FM.scan_db) return false;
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
    if (!fm_spectrum_read(s_bins, FFT_BINS,
                          (uint32_t)(esp_timer_get_time() / 1000), &snap))
        return false;
    ls_wf_feed_t feed = {
        .center_hz = snap.center_hz, .span_hz = snap.span_hz,
        .floor_db = FM_SPECTRUM_FLOOR_DB, .top_db = FM_SPECTRUM_TOP_DB,
        .live = true, .note = FM.lr_sx ? "1-bit IQ" : "live IQ", .period_ms = FM_SPECTRUM_PERIOD_MS,
    };
    s_fm_native = snap.span_hz * fm_spectrum_zoom_factor();
    return push_live(LS_WF_OWNER_FM, snap.sequence, &feed);
}

static bool pump_fm(void)
{
    if (app_uses_lr(LS_RSEL_FM) || (FM.lr_iq_active && !FM.lr_sx)) {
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
    detail(n, f.span_hz);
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

static bool s_lora_held;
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
    /* RF SURVEY takes the same tap at its whole width. */
    static unsigned zoomed = 1;
    const unsigned zoom = lr_spec_zoom_factor();
    if (zoomed > 1 && zoom == 1) ls_wf_zoom_drop();
    zoomed = zoom;
    lr_spec_line snap;
    if (!lr_spec_read(s_bins, &snap, now))
        return idle(LS_WF_IDLE_WAITING, ls_rsel_sx_iq() ? "Waiting for SX IQ" : "Waiting for LR IQ");
    ls_wf_feed_t f = {
        .center_hz = snap.center_hz, .span_hz = snap.span_hz,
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

/* The waterfall's LR session has no consumer: this tag tells it apart from
   RF SURVEY's, and lora_stop ends only its own (lr_wf_stop_if), never FM's,
   P25's or an app's after a refused restart. */
static const char s_wf_lr_tag;
#define WF_LR_TAG ((void *)&s_wf_lr_tag)

static bool lr_decoder_active(void)
{
    return lr_spec_center() || FM.lr_iq_active || P25.lr_iq_active;
}

/* 125 kHz of I/Q round `hz`, transformed here: the SX1262's live view, a
   decoder's own stream, and the LR2021 without its program. */
static bool pump_lora_iq(uint32_t hz)
{
    s_lr_mode = true;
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
    if (rx_lr_bind) rx_lr_bind(RX_FALLS,true);
    if (lr_wf_start_consumer(hz, NULL, WF_LR_TAG) != ESP_OK) {
        if (rx_lr_bind) rx_lr_bind(RX_FALLS,false);
        return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_iq_session_failed, "LR IQ session failed"));
    }
    s_lr_owned = true;
    return pump_lr_line();
}

/* The window a row in dB is drawn through: the middle of the noise is the
   dark end, so its ups and downs stay under the first colour, and the top is
   a little over the strongest signal, never closer than 34 dB nor further
   than 56. It moves slowly, so a burst does not change what the noise looks
   like. Scales the row to 0..1. Columns not measured yet are no floor, and a
   row still filling (`part`) teaches the scale nothing: it is drawn through
   the one there is, or its own when it is the first. */
/* The trace shows this much under the middle of the noise, dB. */
#define SWEPT_FOOT 8.0f
/* The colours begin this much under it: the noise is just not black. */
#define SWEPT_DARK 1.0f
/* The smallest level the LR2021 can report, dBm: no axis goes under it. */
#define SWEPT_LEAST -178.5f
static uint8_t s_swept_dark;
static bool swept_scale(const float *db, int n, bool part, int least)
{
    static EXT_RAM_BSS_ATTR float got[LS_WF_BINS_MAX];
    float peak = LR_CHIP_WF_EMPTY;
    int have = 0;
    for (int i = 0; i < n; i++) if (db[i] > LR_CHIP_WF_EMPTY) {
        got[have++] = db[i];
        if (db[i] > peak) peak = db[i];
    }
    if (have < least) return false;
    float mid = lr_wide_rank(got, have, 1, 45);
    if (mid < SWEPT_LEAST + SWEPT_FOOT) mid = SWEPT_LEAST + SWEPT_FOOT;
    float top = peak + 3;
    if (top < mid + 34) top = mid + 34;
    if (top > mid + 56) top = mid + 56;
    /* The quietest of the last rows, two blocks of eight: a burst as wide as
       the picture must not lift the floor and leave the next rows black. */
    static float low[2];
    static uint8_t rows;
    if (!s_lora_window_seeded) {
        s_lora_window_seeded = !part;
        s_lora_floor_db = low[0] = low[1] = mid; s_lora_top_db = top;
        rows = 0;
    }
    if (!part) {
        if (++rows >= 8) { rows = 0; low[1] = low[0]; low[0] = mid; }
        else if (mid < low[0]) low[0] = mid;
        s_lora_floor_db += ((low[0] < low[1] ? low[0] : low[1]) - s_lora_floor_db) / 8;
        s_lora_top_db += (top - s_lora_top_db) / (top > s_lora_top_db ? 6 : 40);
    }
    const float foot = s_lora_floor_db - SWEPT_FOOT, range = s_lora_top_db - foot;
    s_swept_dark = (uint8_t)((SWEPT_FOOT - SWEPT_DARK) / range * 255);
    for (int i = 0; i < n; i++) {
        const float v = (db[i] - foot) / range;
        s_bins[i] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
    return true;
}

/* As many points as the plot has pixels, so none is stretched or squeezed;
   half as many where that is more than the picture holds. */
static int plot_points(void)
{
    int n = ls_wf_plot_px();
    if (!n) n = 500;
    while (n > LS_WF_BINS_MAX) n = (n + 1) / 2;
    return n < 256 ? 256 : n;
}
/* RSSI takes a point's time for each: one to two pixels, and none closer than
   the narrowest filter tells apart. */
static int rssi_points(uint32_t span)
{
    const uint32_t most = (uint32_t)plot_points() / 2, can = span / LR20XX_SCAN_BW_MIN_HZ;
    const uint32_t n = can < most ? can : most;
    return n < LS_LORA_SCAN_BINS ? LS_LORA_SCAN_BINS : (int)n;
}

/* Closer than this the noise in so narrow a filter is under the capture's
   smallest step, and weak signals go with it. */
#define LR_ZOOM_MIN_HZ 60000u
/* The part of lo..hi that ZOOM shows. */
static void lr_zoomed(uint32_t *lo, uint32_t *hi)
{
    if (s_lr_zoom <= 1) return;
    const uint32_t span = (*hi - *lo) / s_lr_zoom;
    int64_t at = (int64_t)(s_lr_zoom_hz ? s_lr_zoom_hz : *lo + (*hi - *lo) / 2) - span / 2;
    if (at > (int64_t)*hi - span) at = (int64_t)*hi - span;
    if (at < *lo) at = *lo;
    *lo = (uint32_t)at; *hi = *lo + span;
}
/* A live view next to the end of a tuning range keeps its width. */
static void lr_inside(uint32_t *lo, uint32_t *hi)
{
    uint32_t r[2][2];
    const uint32_t span = *hi - *lo, mid = *lo + span / 2;
    const int n = ls_wf_source_limits(LS_WF_SRC_LORA, r, 2);
    for (int i = 0; i < n; i++) if (mid >= r[i][0] && mid <= r[i][1] && r[i][1] - r[i][0] >= span) {
        if (*lo < r[i][0]) *lo = r[i][0];
        if (*lo > r[i][1] - span) *lo = r[i][1] - span;
        *hi = *lo + span;
    }
}

/* lo..hi off the radio, from its own task: the LR2021's FFT where it can. */
static bool pump_scan(uint32_t lo, uint32_t hi, bool lr2021)
{
    static EXT_RAM_BSS_ATTR float db[LS_WF_BINS_MAX];
    _Static_assert(LR_CHIP_WF_MAX <= LS_WF_BINS_MAX, "a row fits");
    static lr_wide_floor_t floor;
    static uint32_t floor_lo, floor_hi;
    static int floor_n;
    static bool floor_fft;
    if (s_scan_why && esp_timer_get_time() - s_scan_why_at < 2000000) return idle(LS_WF_IDLE_FAILED, s_scan_why);
    s_scan_why = NULL;
    if (!s_chip_owned) {
        if (!lora_hold()) return false;
        s_chip_seen = 0;
        floor_n = 0;                    /* back from another view: its scale is not this one's */
    }
    const lr_chip_wf_cfg_t cfg = { lo, hi, lr2021 && !s_chip_off ? plot_points() : 0, rssi_points(hi - lo) };
    s_chip_owned = true;
    if (lr_chip_wf_start(&cfg) != ESP_OK) {
        const bool busy = ls_lora_scanning();
        lora_stop();
        s_scan_why = "LoRa scan failed; retry RADIO";
        s_scan_why_at = esp_timer_get_time() - (busy ? 2000000 : 0);
        return idle(busy ? LS_WF_IDLE_BUSY : LS_WF_IDLE_FAILED, busy ? "LoRa busy: another scan" : s_scan_why);
    }
    /* Claimed before the first row, so a slow one is "waiting for the
       receiver" and not "no receiver". */
    ls_wf_claim(LS_WF_OWNER_LORA, s_lr_mode ? "LR LIVE" : "LR SWEEP");
    lr_chip_wf_row_t row;
    if (!lr_chip_wf_read(db, &row, s_chip_seen)) return true;
    s_chip_seen = row.serial;
    /* Every look is a new serial. A pass that is over within a tenth of a
       second is shown when it is done; a longer one as it grows. */
    static int64_t shown_us;
    const int64_t now_us = esp_timer_get_time();
    if (!row.done && now_us - shown_us < 100000 && now_us >= shown_us) return true;
    shown_us = now_us;
    if (floor_lo != lo || floor_hi != hi || floor_n != row.n || floor_fft != row.fft) {
        floor.on = false; s_lora_window_seeded = false;
        floor_lo = lo; floor_hi = hi; floor_n = row.n; floor_fft = row.fft;
    }
    if (row.fft && row.done && hi - lo > 5000000) lr_wide_level(&floor, db, row.n);
    if (!swept_scale(db, row.n, !row.done, row.n / 4)) return true;       /* too little to measure the scale on yet */
    /* What the view cannot promise, measured: in steps, so it stands still. */
    static char note[48];
    if (row.fft && !row.gap_ms) snprintf(note, sizeof(note), "FFT; first row on its way");
    else if (row.fft) snprintf(note, sizeof(note), "FFT; bursts under %lu ms can be missed", (unsigned long)(row.gap_ms + 9) / 10 * 10);
    const ls_wf_feed_t f = {
        .center_hz = lo + (hi - lo) / 2, .span_hz = hi - lo,
        .floor_db = s_lora_floor_db - SWEPT_FOOT, .top_db = s_lora_top_db, .dark = s_swept_dark,
        .live = true, .scaled = true, .note = row.fft ? note : "swept",
        .period_ms = row.period_ms,
    };
    if (!row.done) { ls_wf_preview(LS_WF_OWNER_LORA, s_bins, row.n, &f); return true; }
    s_dbg_row_ms = row.period_ms;
    /* One picture can contain several full passes over the band. Count
       them before display averaging, decimation or HOLD discards a row. */
    s_visits += row.passes;
    s_visit_ms = (uint32_t)(esp_timer_get_time() / 1000);
    detail(row.points, f.span_hz);
    ls_wf_push(LS_WF_OWNER_LORA, s_bins, row.n, &f);
    return true;
}

static void wide_end(ls_wf_src_t next)
{
    if (!s_wide.on) return;
    s_wide.on = false;
    s_lr_zoom = 1;
    s_rtl->stop();
    s_live_owner = LS_WF_OWNER_NONE;
    s_fm_seq_have = false;
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    if (next == LS_WF_SRC_P25 || s_borrow_sdr != LS_RSEL_NONE) return;
    /* FM starts from its settings, so what it was on goes there. */
    if (FM.mode != FM_MODE_SCAN) (void)lakeshark_fm_set_freq(FM.freq_hz);
    ls_tui_radio_want("FM");
}

/* A wide live view or a sweep, with FM's own receiver parked. */
static bool pump_wide(void)
{
    static EXT_RAM_BSS_ATTR ls_wf_rtl_row_t row;
    static char note[48];                /* ours: the module and its words may go */
    static uint32_t was_lo, was_hi;
    if (!s_wide.on) {
        s_want = LS_WF_SRC_FM;           /* AUTO would lose it with FM's stream */
        s_wide.on = true;
        s_lr_zoom = 1;
        was_hi = 0;
        fm_spectrum_enable(false);
        scan_engine_stop();
        if (s_borrow_sdr == LS_RSEL_NONE) ls_tui_radio_want(NULL);
    }
    uint32_t lo, hi;
    ls_wf_source_get_view(LS_WF_SRC_FM, NULL, &lo, &hi);
    lr_zoomed(&lo, &hi);
    if (lo != was_lo || hi != was_hi) { was_lo = lo; was_hi = hi; s_lora_window_seeded = false; }
    if (!s_rtl->want(lo, hi, plot_points(), FM.gain_tenths))
        return idle(LS_WF_IDLE_FAILED, "Not a span the RTL-SDR takes");
    ls_wf_claim(LS_WF_OWNER_FM, "RTL-SDR");
    int got = 0;
    for (int i = 0; i < 3 && (got = s_rtl->row(&row)) > 0; i++) {
        if (row.lo != lo || row.hi != hi || !swept_scale(row.db, row.n, !row.done, row.n / 20)) continue;
        snprintf(note, sizeof(note), "%s", row.note);
        const ls_wf_feed_t f = {
            .center_hz = lo + (hi - lo) / 2, .span_hz = hi - lo,
            .floor_db = s_lora_floor_db - SWEPT_FOOT, .top_db = s_lora_top_db, .dark = s_swept_dark,
            .live = true, .scaled = true, .full_scale = true, .note = note, .period_ms = row.row_us / 1000,
        };
        if (!row.done) { ls_wf_preview(LS_WF_OWNER_FM, s_bins, row.n, &f); continue; }
        detail(row.points, f.span_hz);
        ls_wf_push(LS_WF_OWNER_FM, s_bins, row.n, &f);
    }
    if (got >= 0) return true;
    snprintf(note, sizeof(note), "%s", row.note);
    return idle(LS_WF_IDLE_STARTING, note);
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
    static uint32_t was_lo, was_hi;
    if (was_lo != s_lora_min_hz || was_hi != s_lora_max_hz || !s_w16_serial) {
        was_lo = s_lora_min_hz; was_hi = s_lora_max_hz; s_lora_window_seeded = false;
    }
    if (!ls_w16_spec_read(&row, s_w16_serial) || row.lo_hz != s_lora_min_hz || row.hi_hz != s_lora_max_hz) {
        if (s_w16_serial) return true;          /* between two passes */
        static char first[24];
        snprintf(first, sizeof(first), "first pass, %lu s", (unsigned long)(w16_spec_pass_ms(s_lora_max_hz - s_lora_min_hz) + 999) / 1000);
        return idle(LS_WF_IDLE_STARTING, first);
    }
    s_w16_serial = row.serial;
    static EXT_RAM_BSS_ATTR float db[W16_SPEC_BINS];
    for (int i = 0; i < W16_SPEC_BINS; i++) db[i] = row.db[i];
    if (!swept_scale(db, W16_SPEC_BINS, false, 8)) return true;
    const ls_wf_feed_t f = {
        .center_hz = row.lo_hz + (row.hi_hz - row.lo_hz) / 2, .span_hz = row.hi_hz - row.lo_hz,
        .floor_db = s_lora_floor_db - SWEPT_FOOT, .top_db = s_lora_top_db, .dark = s_swept_dark, .mark_hz = row.lo_hz + (row.hi_hz-row.lo_hz)/2, .live = true, .note = "swept by the W16",
        .period_ms = row.pass_ms ? row.pass_ms : 1000, .scaled = true, .full_scale = true,
    };
    ls_wf_push(LS_WF_OWNER_LORA, s_bins, W16_SPEC_BINS, &f);
    return true;
}
#endif

static uint32_t s_channel_hz;      /* the LoRa channel the view opened on */
static bool pump_lora(void)
{
#if LS_HAS_SLIDES || LS_W16_HOST
    if (ls_wf_source_w16()) return pump_w16();
#endif
    uint32_t hz = 0, span = ls_wf_source_lr_chip_get() ? 250000 : 125000;
    const view_t *view = view_of(LS_WF_SRC_LORA);
    if (!s_lora_band_set && view->hi[LS_WF_VIEW_SWEEP]) {
        s_lora_band_set = true;
        s_lora_min_hz = view->lo[LS_WF_VIEW_SWEEP]; s_lora_max_hz = view->hi[LS_WF_VIEW_SWEEP];
    }
    bool sweep = false;
    const ls_lora_cfg_t *cfg = ls_lora_cfg();
    if (s_want == LS_WF_SRC_FM) {
        hz = FM.freq_hz;
        if (FM.mode == FM_MODE_SCAN && FM.scan_stop_hz > FM.scan_start_hz) {
            span = FM.scan_stop_hz - FM.scan_start_hz;
            sweep = span > 125000;
            s_lora_min_hz = FM.scan_start_hz; s_lora_max_hz = FM.scan_stop_hz;
        }
    } else if (s_want == LS_WF_SRC_P25) hz = s_tune_freq_hz;
    else if (s_view_hz) hz = s_view_hz;
    else if (view->set ? view->view == LS_WF_VIEW_SWEEP : !cfg && !s_channel_hz) {
        span = s_lora_max_hz - s_lora_min_hz;
        hz = s_lora_min_hz + span / 2;
        sweep = true;
    } else if (view->set && view->hi[LS_WF_VIEW_LIVE]) {
        span = view->hi[LS_WF_VIEW_LIVE] - view->lo[LS_WF_VIEW_LIVE];
        hz = view->lo[LS_WF_VIEW_LIVE] + span / 2;
    } else {
        /* The SX1262 has no LoRa settings while it streams I/Q. Reading that
           as "no channel, sweep" gave the radio back on every other pump. */
        if (cfg) s_channel_hz = cfg->freq_hz;
        hz = s_channel_hz;
    }
    ls_rsel_hw_t hw; ls_rsel_hw(&hw);
    if (lr_decoder_active() && !s_lr_owned && s_chip_owned) lora_stop();   /* a decoder took the chip */
    if (lr_spec_center() && !s_lr_owned) return pump_lora_iq(lr_spec_center());
    if (!sweep && span < 25000) span = 25000;
    /* The LR2021 parks with its own FFT at any width; without it, and on the
       T-Display's SX1262 (its sign pins), a live view is 125 kHz of I/Q. */
    const bool ours = s_want != LS_WF_SRC_FM && s_want != LS_WF_SRC_P25 && !s_lr_span;
    const bool iq = !sweep && ((hw.lora_lr20xx && !(ours && (ls_wf_source_lr_chip_get() || span > 125000))) || hw.sx_iq);
    if (iq ? s_chip_owned : s_lr_owned) { lora_stop(); ls_wf_claim(LS_WF_OWNER_NONE, NULL); }
    if (iq) return pump_lora_iq(hz);
    if (s_lr_mode == sweep) ls_wf_claim(LS_WF_OWNER_NONE, NULL);          /* the other way of looking */
    s_lr_mode = !sweep; lr_spec_enable(false); lr_span_enable(false);
    uint32_t lo = s_lora_min_hz, hi = s_lora_max_hz;
    if (!sweep) { lo = hz > span / 2 ? hz - span / 2 : 0; hi = lo + span; lr_inside(&lo, &hi); }
    lr_zoomed(&lo, &hi);
    if (hw.lora_lr20xx && !ls_lora_rx_range_ok(wf_caps(), lo, hi))
        return idle(LS_WF_IDLE_FAILED, LS_TEXT(t_ls_wf_source_lr_sweeps_104_1500, "LR sweeps 104-1500 or 1500-2740 MHz"));
    /* A live I/Q capture (FM, P25, an app) holds the chip's SPI lock for its
       whole run, and the worker would wait on it for as long as it lasts. */
    if (hw.lora_lr20xx && !s_chip_owned && lr20xx_stream_source2_active())
        return idle(LS_WF_IDLE_BUSY, "LoRa busy: I/Q stream");
    return pump_scan(lo, hi, hw.lora_lr20xx);
}

static void lora_stop(void)
{
#if LS_HAS_SLIDES || LS_W16_HOST
    if (s_w16_on) { s_w16_on = false; s_w16_serial = 0; ls_w16_spec_stop(); }
#endif
    if (s_lora_held) s_dbg_stops++;
#ifdef ESP_PLATFORM
    /* The radio's tasks end on their own time; the receiver worker reaps them
       and hands the mesh its radio back (ls_wf_source_finish_close). */
    if (s_chip_owned || s_lr_owned) {
        const unsigned close = (s_chip_owned ? CLOSE_CHIP : 0) | (s_lr_owned ? CLOSE_IQ : 0) |
                               (s_lora_held ? CLOSE_MESH : 0);
        s_chip_owned = s_lr_owned = s_lora_held = false;
        if (close & CLOSE_MESH) s_close_task = xTaskGetCurrentTaskHandle();
        atomic_fetch_or(&s_close,close);
        if (close & CLOSE_CHIP) (void)lr_chip_wf_try_stop();   /* tell it now */
        if (ls_tui_radio_wake) ls_tui_radio_wake();
    }
#endif
    if (s_chip_owned) { lr_chip_wf_stop(); s_chip_owned = false; }
    if (s_lr_owned) { lr_wf_stop_if(NULL, WF_LR_TAG); if (rx_lr_bind) rx_lr_bind(RX_FALLS,false); s_lr_owned = false; }
    if (s_live_owner == LS_WF_OWNER_LORA) s_live_owner = LS_WF_OWNER_NONE;
    if (s_lora_held) {
        ls_mesh_radio_hold(false);
        s_lora_held = false;
    }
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

/* The live view goes to `hz`: the app's own while it asked for one, else the
   remembered one, its span kept. */
static void live_to(uint32_t hz)
{
    if (s_app_view || s_want == LS_WF_SRC_P25 || s_want == LS_WF_SRC_FM) { s_view_hz = hz; return; }
    const view_t *v = view_of(LS_WF_SRC_LORA);
    uint32_t half = (v->hi[LS_WF_VIEW_LIVE] - v->lo[LS_WF_VIEW_LIVE]) / 2;
    if (!half) half = 125000;
    s_view_hz = 0;
    view_keep(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, hz - half, hz + half);
}
static uint32_t live_hz(void)
{
    const view_t *v = view_of(LS_WF_SRC_LORA);
    return s_view_hz ? s_view_hz : v->lo[LS_WF_VIEW_LIVE] + (v->hi[LS_WF_VIEW_LIVE] - v->lo[LS_WF_VIEW_LIVE]) / 2;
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
    return FM.mode != FM_MODE_SCAN && !s_wide.on && !app_uses_lr(LS_RSEL_FM) && !FM.lr_iq_active;
}
/* The picture was dragged off its dial. The draw calls this every frame, with
   the dial of the last row that came: without a drag that is no wish of
   anybody's, and it took a typed frequency back before its first row. */
static bool s_panned;
bool ls_wf_source_pan(ls_wf_owner_t owner,uint32_t dial,int offset,bool moving)
{
    if (s_wide.on) return false;
    if (owner==LS_WF_OWNER_FM || (owner==LS_WF_OWNER_LORA && FM.lr_iq_active))
        return fm_pan_request(dial,offset,moving);
    if (owner!=LS_WF_OWNER_LORA || (!s_lr_owned && !s_chip_owned) || !s_lr_mode || s_lr_span) return false;
    if (!offset && !moving && !s_panned) return true;
    s_panned = offset || moving;
    static uint32_t last;
    const uint32_t now=esp_timer_get_time()/1000, hz=(uint32_t)((int64_t)dial+offset);
    if ((!moving || now-last>=210) && hz!=live_hz() && ls_lora_rx_range_ok(ls_lora_caps(),hz,hz)) {
        live_to(hz);
        last=now;
    }
    return true;
}

bool ls_wf_source_zoom(ls_wf_owner_t owner, unsigned factor, uint32_t hz)
{
    if (owner == LS_WF_OWNER_LORA && factor <= 1) { s_lr_zoom = 1; (void)lr_spec_zoom(1, 0); }
    const bool dongle = owner == LS_WF_OWNER_FM && s_wide.on;
    if ((owner == LS_WF_OWNER_LORA && s_chip_owned) || dongle) {
        /* The radio looks closer: worth it while its points get finer. */
        uint32_t lo, hi;
        ls_wf_source_get_view(dongle ? LS_WF_SRC_FM : LS_WF_SRC_LORA, NULL, &lo, &hi);
        const uint32_t least = dongle ? 25000 : ls_wf_source_lr_chip_get() ? LR_ZOOM_MIN_HZ : LS_LORA_SCAN_BINS * LR20XX_SCAN_BW_MIN_HZ;
        if (factor > 1 && (hi - lo) / factor < least) return false;
        s_lr_zoom = (uint8_t)factor;
        s_lr_zoom_hz = factor > 1 ? hz : 0;
        return true;
    }
    /* A decoder's I/Q, and P25's, are looked at closer as FM's is. The wide
       span is another tap, without one. */
    if (owner == LS_WF_OWNER_LORA) return s_lr_mode && lr_spec_center() && !s_lr_span_seen_ms && lr_spec_zoom(factor, hz);
    if (owner == LS_WF_OWNER_P25) return p25_spectrum_zoom(factor, hz);
    if (owner != LS_WF_OWNER_FM) return false;
    if (factor > 1 && !fm_zoomable()) return false;
    if (factor * s_fm_base > FM_SPECTRUM_ZOOM_MAX) return false;
    return fm_spectrum_zoom(factor * s_fm_base, hz);
}

/* Whether the LR2021 on this board has that live span now. */
static bool lr_live_has(uint32_t span)
{
    ls_rsel_hw_t hw;
    ls_rsel_hw(&hw);
    return (hw.lora_lr20xx && (span <= 125000 || ls_wf_source_lr_chip_get())) || (hw.sx_iq && span == 125000);
}

#include "ls_wf_view.inc"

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
            if (!ls_lora_rx_range_ok(wf_caps(), hz, hz))
                return tune_refused(ls_rsel_sx_iq() ? "outside SX1262 range" :
                                    hz < LS_LORA_RX_EXT_MIN_HZ ? "below LR2021 range (85 MHz)" : "outside LR2021 range");
            if (FM.lr_iq_active && ls_wf_source_get() == LS_WF_SRC_FM)
                return fm_marker(hz);
            if (s_chip_owned) {
                if (lr_decoder_active()) return false;
                s_panned = false;
                live_to(hz);       /* the running view moves on the next pump */
                if (s_lr_zoom > 1) s_lr_zoom_hz = hz;
                return true;
            }
            if (!s_lr_owned) return false;
            if (s_want == LS_WF_SRC_FM) return fm_marker(hz);
            if (s_want == LS_WF_SRC_P25) lakeshark_p25_set_freq(hz);
            else { s_panned = false; live_to(hz); }
            return true;
        }
        /* From a sweep to that signal, live. */
        if (s_want != LS_WF_SRC_FM && s_want != LS_WF_SRC_P25 && lr_live_has(125000)) {
            uint32_t lo, hi, half;
            const char *why = NULL;
            ls_wf_source_remembered(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, &lo, &hi);
            half = (hi - lo) / 2;
            return ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, hz > half ? hz - half : 0, hz + half, &why) ||
                   tune_refused(why);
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
    ls_wf_set_zoomer(ls_wf_source_zoom);
    views_save(false);
    if (fm_spectrum_zoom_factor() > 1 && (ls_wf_source_get() != LS_WF_SRC_FM || !fm_zoomable())) {
        (void)fm_spectrum_zoom(1, 0);
        ls_wf_zoom_drop();
    }
    if (p25_spectrum_zoom_factor() > 1 && ls_wf_source_get() != LS_WF_SRC_P25) {
        (void)p25_spectrum_zoom(1, 0);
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
        if (s_lr_owned || s_chip_owned || s_lora_held || ls_wf_source_w16()) lora_stop();
        /* Decoder taps do not own field DIRECT. */
    }

    if (use != LS_WF_SRC_C6) c6_stop();
    if (use == LS_WF_SRC_FM && s_fm_base > 1 && fm_zoomable() && fm_spectrum_zoom_factor() < s_fm_base)
        (void)fm_spectrum_zoom(s_fm_base, 0);

    const bool dongle = use == LS_WF_SRC_FM && wide();
    if (!dongle) wide_end(use);

    if (s_borrow_sdr != LS_RSEL_NONE && (use == LS_WF_SRC_FM || use == LS_WF_SRC_P25)) {
        const char *endpoint = s_borrow_sdr == LS_RSEL_SDR_HACKRF ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB;
        const ls_borrow_mode_t mode = dongle ? LS_BORROW_DIRECT : use == LS_WF_SRC_P25 ? LS_BORROW_P25 : LS_BORROW_FM;
        const ls_borrow_result_t r = ls_radio_borrow(endpoint, LS_BORROW_FALLS, mode);
        if (r != LS_BORROW_READY) {
            idle(r == LS_BORROW_PENDING ? LS_WF_IDLE_STARTING : LS_WF_IDLE_BUSY,
                 r == LS_BORROW_PENDING ? "Waiting for receiver startup" : "Another app is using this radio");
            return;
        }
    }

    bool ok = false;
    if (dongle) ok = pump_wide();
    else switch (use) {
    case LS_WF_SRC_C6:   ok = pump_c6();   break;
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
    ls_wf_set_tuner(use == LS_WF_SRC_LORA && !ls_wf_source_w16() && !s_lr_mode && !packet_band && !lr_live_has(125000)
                    ? NULL : tune_marker);
    if ((use == LS_WF_SRC_FM && !dongle && !fm_running() && !FM.lr_iq_active) ||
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
#ifdef ESP_PLATFORM
    /* The caller takes the chip at once. A pass is a few milliseconds. */
    if (s_chip_owned) { lr_chip_wf_stop(); s_chip_owned = false; }
#endif
    lora_stop();
    return true;
}

void ls_wf_source_release(void)
{
    s_scan_why = NULL; s_lr_zoom = 1;
    wide_end(LS_WF_SRC_FM);
    if (s_borrow_sdr != LS_RSEL_NONE) ls_radio_borrow_leave(LS_BORROW_FALLS);
    s_borrow_sdr = LS_RSEL_NONE;
    ls_wf_source_listen();
    views_save(true);
    c6_stop();
    s_det_points = 0;
    s_app_view = false;
    s_view_hz = s_channel_hz = 0; s_lr_mode = false; s_lr_span_seen_ms = 0;
    s_last_src = LS_WF_SRC_AUTO;
    lr_spec_enable(false); lr_span_enable(false);
    /* No field DIRECT ownership was acquired here. */
    fm_spectrum_enable(false);
    s_live_owner = LS_WF_OWNER_NONE;
    p25_feed(false);
    lora_stop();
    s_fm_seq_have = false;
    s_active = LS_WF_SRC_AUTO;
}

bool ls_wf_source_finish_close(void)
{
#ifdef ESP_PLATFORM
    const unsigned close = atomic_load(&s_close);
    if ((close & CLOSE_CHIP) && !lr_chip_wf_try_stop()) return true;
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
