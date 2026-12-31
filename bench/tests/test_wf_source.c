/* LS_TEST_SOURCES: ${FW}/components/apps/tui/ls_wf_source.c, against fakes */

#include "ls_test.h"
#include "ls_field.h"
#include "ls_radio_select.h"
#include "lr_iq_spectrum.h"
#include "lr_chip_wf.h"
#include "../../app-sdk/include/lakeshark_fft_window.h"
#include "lr_wf_session.h"

#include <string.h>

#include "esp_timer.h"
#include "ls_wf_source.h"
#include "ls_waterfall.h"
#include "ls_lora.h"
#include "ls_mesh.h"
#include "ls_tui_screen.h"
#include "lakeshark_backend.h"
#include "p25_state.h"
#include "iq_app_control.h"
#include "apps/p25/p25_spectrum.h"
#include "apps/p25/p25_program.h"
#include "apps/fm/fm_state.h"
#include "apps/fm/fm_spectrum.h"
#include "apps/fm/fm_hf.h"

/* ---- the widget ------------------------------------------------------- */

static uint32_t g_marker;
uint32_t ls_wf_marker_hz(void) { return g_marker; }
static ls_wf_owner_t g_owner;
static int           g_claims_none;
/* Every change of owner, which on the real widget throws the history away. */
static int           g_owner_changes;
static int           g_pushes;
static float         g_row[LS_WF_BINS_MAX];
static int           g_row_n;
static ls_wf_feed_t  g_feed;
static int g_previews;
void ls_wf_preview(ls_wf_owner_t owner, const float *bins, int n,
                   const ls_wf_feed_t *feed)
{
    (void)owner; (void)bins; (void)n; (void)feed;
    ++g_previews;
}

void ls_wf_claim(ls_wf_owner_t owner, const char *label)
{
    (void)label;
    if (owner == g_owner) return;
    g_owner = owner;
    g_owner_changes++;
    if (owner == LS_WF_OWNER_NONE) g_claims_none++;
}

void ls_wf_push(ls_wf_owner_t owner, const float *bins, int n,
                const ls_wf_feed_t *feed)
{
    /* Refused from anyone but the owner, as the real one does. */
    if (owner != g_owner || !bins || n <= 0) return;
    if (n > LS_WF_BINS_MAX) n = LS_WF_BINS_MAX;
    memcpy(g_row, bins, sizeof(float) * (size_t)n);
    g_row_n = n;
    if (feed) g_feed = *feed;
    g_pushes++;
}

/* ---- the SX1262 sweep -------------------------------------------------- */

static unsigned g_radio_calls;
static bool     g_scanning, g_scan_ours;
static uint32_t g_scan_lo, g_scan_hi;
static int      g_begins, g_retunes, g_ends;
static int g_scan_stops;
static int      g_looks = 1, g_look;
static esp_err_t g_scan_result;

bool ls_field_owned(void) { return false; }

static bool g_parked;
bool ls_lora_present(void)  { return !g_parked; }
/* An SX1262 unless a case says otherwise. */
static uint32_t g_caps;
uint32_t ls_lora_caps(void) { return g_parked ? 0 : g_caps; }
/* An FSK session on the chip, and whether a background receiver (P25 or
   ADS-B) holds it. */
static bool g_fsk, g_bg;
bool ls_lora_fsk_active(void) { return g_fsk; }
bool ls_mesh_radio_bg(void) { return g_bg; }
bool ls_lora_scanning(void) { return g_scanning; }

esp_err_t ls_lora_scan_begin(uint32_t lo, uint32_t hi)
{
    ++g_radio_calls;
    if (g_scan_result != ESP_OK) return g_scan_result;
    if (g_scanning && !g_scan_ours) return ESP_ERR_INVALID_STATE;
    g_scan_ours = true;
    if (g_scanning && lo == g_scan_lo && hi == g_scan_hi) return ESP_OK;
    if (g_scanning) g_retunes++;
    else            g_begins++;
    g_scanning = true;
    g_scan_lo = lo;
    g_scan_hi = hi;
    g_look = 0;
    return ESP_OK;
}

/* An LR2021 that takes the band whole when asked to. */
static bool g_wide_chip, g_quiet;
static int g_wide_asked;
void lr20xx_scan_wide(int cols) { g_wide_asked = cols; }
bool lr20xx_scan_fft_ok(void) { return g_wide_chip; }
bool lr20xx_scan_is_wide(void) { return g_wide_chip && g_wide_asked && g_scanning; }
int lr20xx_scan_wide_cols(void) { return lr20xx_scan_is_wide() ? g_wide_asked : 0; }
int lr20xx_scan_wide_points(void) { return 4 * g_wide_asked; }
int lr20xx_scan_wide_at(void) { return g_wide_asked * g_look / g_looks; }
uint32_t lr20xx_scan_wide_passes(void) { return 3; }
uint32_t lr20xx_scan_wide_gap_ms(void) { return 34; }

int ls_lora_scan_pass(float *dbm, int n, bool *row_done)
{
    if (row_done) *row_done = false;
    if (!g_scanning || !dbm || n <= 0) return 0;
    for (int i = 0; i < n; i++) dbm[i] = (i == n / 2 && !g_quiet) ? -60.0f : -120.0f;
    if (++g_look >= g_looks) {
        g_look = 0;
        if (row_done) *row_done = true;
    }
    return n;
}

esp_err_t ls_lora_scan_end(void)
{
    ++g_radio_calls;
    if (g_scanning) g_ends++;
    g_scanning = g_scan_ours = false;
    return ESP_OK;
}

/* ---- the mesh's lease on the radio ------------------------------------- */

static bool g_mesh_parks;   /* whether the mesh lets go the moment it is asked */
static bool g_hold_asked;

bool ls_mesh_radio_held(void) { return g_hold_asked && g_mesh_parks; }

bool ls_mesh_radio_hold(bool on)
{
    ++g_radio_calls;
    g_hold_asked = on;
    return on ? ls_mesh_radio_held() : true;
}

/* ---- the FM receiver --------------------------------------------------- */

static float s_scan_db[FM_SCAN_BINS_MAX];
fm_state_t FM = { .scan_db = s_scan_db };
static bool        g_fm_streaming;
static int         g_fm_mode_asked = -1;
static const char *g_radio_asked;
static bool g_fm_spectrum_enabled;
static bool g_fm_spectrum_ready;
void fm_spectrum_enable(bool on) { g_fm_spectrum_enabled = on; }
bool fm_spectrum_read(float *bins, int n, uint32_t now,
                       fm_spectrum_snapshot_t *snapshot)
{
    if (!g_fm_spectrum_enabled || !g_fm_spectrum_ready) return false;
    for (int i = 0; i < n; ++i) bins[i] = i == n / 2 ? 0.8f : 0.1f;
    *snapshot = (fm_spectrum_snapshot_t){100000000, 256000, now, 99};
    return true;
}

void fm_get_receiver_status(ls_iq_control_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->receiver_streaming = g_fm_streaming;
}

static int g_scan_restarts;
static int g_demod = FM_HF_AM;         /* what AM mode demodulates as */
static bool g_slow_mode;                /* the receive task has not taken the mode yet */
static int g_landing = -1;
void lakeshark_fm_set_mode(int mode) { g_fm_mode_asked = mode; if (g_slow_mode) g_landing = mode; else FM.mode = mode; }
void lakeshark_fm_set_rx(int rx)
{
    if (rx >= FM_RX_AM) g_demod = rx - FM_RX_AM;
    lakeshark_fm_set_mode(rx == FM_RX_NFM ? FM_MODE_LISTEN : rx == FM_RX_WFM ? FM_MODE_WFM : FM_MODE_AM);
}
int lakeshark_fm_rx(void) { return FM.mode == FM_MODE_LISTEN ? FM_RX_NFM : FM.mode == FM_MODE_WFM ? FM_RX_WFM : FM.mode == FM_MODE_AM ? FM_RX_AM + g_demod : -1; }
static bool g_fm_locked;
static uint32_t g_fm_lock_hz;
/* Mirrors the real one: a lock refuses a tune somewhere else rather than
   dragging itself along to the new frequency. */
bool lakeshark_fm_set_freq(uint32_t hz)
{
    if (g_fm_locked && hz != g_fm_lock_hz) return false;
    if ((g_landing >= 0 ? g_landing : (int)FM.mode) == FM_MODE_AIS && hz != 162000000u) return false;
    FM.freq_hz = hz;
    return true;
}
void lakeshark_fm_frequency_lock(bool on) { g_fm_locked=on;g_fm_lock_hz=on?FM.freq_hz:0; }
bool lakeshark_fm_frequency_locked(void) { return g_fm_locked; }
uint32_t lakeshark_fm_frequency_lock_hz(void) { return g_fm_lock_hz; }
void lakeshark_fm_scan_restart(void) { ++g_scan_restarts; }
void ls_tui_radio_want(const char *mode_name) { g_radio_asked = mode_name; }

/* ---- P25, which nothing here selects ------------------------------------ */

static bool g_p25_ready;
static p25_spectrum_snapshot_t g_p25_snap;
static bool g_p25_feed;
static bool g_p25_streaming;
static uint32_t g_p25_tuned;
static bool g_field_ready,g_field_direct;
static uint32_t g_field_frequency;

void p25_get_receiver_status(ls_iq_control_status_t *out)
{
    if (out) {memset(out, 0, sizeof(*out));out->receiver_streaming=g_p25_streaming;}
}
static unsigned g_p25_zoom = 1;
bool p25_spectrum_zoom(unsigned factor, uint32_t view_hz) { (void)view_hz; g_p25_zoom = factor; return true; }
unsigned p25_spectrum_zoom_factor(void) { return g_p25_zoom; }
bool p25_spectrum_enabled(void) { return g_p25_feed; }
void p25_spectrum_enable(bool on) { g_p25_feed = on; }
bool p25_spectrum_read(float *out, int n, uint32_t now_ms, uint32_t max_age_ms,
                       p25_spectrum_snapshot_t *snap)
{
    (void)now_ms; (void)max_age_ms;
    if (!g_p25_feed || !g_p25_ready) return false;
    for (int i = 0; i < n; i++) out[i] = 0.5f;
    *snap = g_p25_snap;
    return true;
}
const p25_program_t *p25_program_session(void) { return NULL; }
bool p25_program_step_control_now(int delta) { (void)delta; return false; }
bool p25_program_request_reload_path(const char *path)
{ (void)path; return false; }
int p25_program_last_auto(int set) { return set < 0 ? 1 : set; }

/* ---- between cases ------------------------------------------------------ */

/* The module under test keeps its state in statics, as it does on the board,
   so every case starts by leaving the way a screen does and then clearing the
   fakes - in that order, because leaving is what gives a held radio back. */
p25_state_t P25;
uint32_t s_tune_freq_hz;
static bool g_lr, g_rtl, g_stream_active;
bool lr20xx_stream_source2_active(void) { return g_stream_active; }
static ls_rsel_radio_t g_p25_radio, g_fm_radio;
ls_rsel_radio_t ls_rsel_effective(ls_rsel_job_t job)
{ return job == LS_RSEL_P25 ? g_p25_radio : g_fm_radio; }
static int g_iq_starts, g_iq_stops;
static uint32_t g_iq_hz;
/* The T-Display's SX1262, whose sign I/Q feeds the same session. */
static bool g_sx;
bool ls_rsel_sx_iq(void) { return g_sx; }
void ls_rsel_hw(ls_rsel_hw_t *out)
{
    memset(out, 0, sizeof(*out)); out->present[LS_RSEL_LORA] = true;
    out->lora_caps = g_caps;
    out->lora_lr20xx = g_lr; out->sx_iq = g_sx; out->present[LS_RSEL_SDR_RTL] = g_rtl;
}
static bool g_cfg_gone;
const ls_lora_cfg_t *ls_lora_cfg(void)
{
    static const ls_lora_cfg_t cfg = {.freq_hz = 433920000}; return g_cfg_gone ? NULL : &cfg;
}
/* The waterfall starts its consumer-less session under its own tag and
   stops only that one (lr_wf_stop_if). */
static void *g_iq_ctx;
esp_err_t lr_wf_start_consumer(uint32_t hz, lr_wf_consumer_t consume, void *ctx)
{
    ++g_radio_calls;
    LS_CHECK(!consume && ctx);
    if (g_iq_hz != hz) { ++g_iq_starts; g_iq_hz = hz; g_iq_ctx = ctx; lr_spec_begin(hz); }
    return ESP_OK;
}
bool lr_wf_stop_if(lr_wf_consumer_t consume, void *ctx)
{
    ++g_radio_calls;
    if (consume || !g_iq_hz || ctx != g_iq_ctx) return false;
    ++g_iq_stops; g_iq_hz = 0; g_iq_ctx = NULL; lr_spec_end();
    return true;
}
static void fresh_unbanded(void)
{
    ls_wf_source_release();
    g_parked = false;
    ls_wf_source_lr_chip(false);
    g_scan_result = ESP_OK;
    g_marker = 0;
    lr_spec_end(); g_lr = g_rtl = g_stream_active = false; g_iq_starts = g_iq_stops = 0; g_iq_hz = 0;
    P25.lr_iq_active = false;
    g_p25_radio = g_fm_radio = LS_RSEL_SDR_RTL;
    ls_wf_source_select(LS_WF_SRC_AUTO);
    memset(&FM, 0, sizeof(FM)); FM.scan_db = s_scan_db;
    lakeshark_fm_frequency_lock(false);
    g_owner = LS_WF_OWNER_NONE;
    g_claims_none = g_owner_changes = g_pushes = g_row_n = 0;
    memset(&g_feed, 0, sizeof(g_feed));
    g_scanning = g_scan_ours = false;
    g_wide_chip = g_quiet = false;
    g_begins = g_retunes = g_ends = 0;
    g_looks = 1;
    g_look = 0;
    g_mesh_parks = true;
    g_hold_asked = false;
    g_fsk = g_bg = false;
    g_fm_streaming = false;
    g_p25_streaming=false;
    g_p25_ready=false;
    g_field_ready=false; g_scan_stops=0;
    g_fm_mode_asked = -1;
    g_scan_restarts = 0;
    g_radio_asked = NULL;
    g_caps = 0;
    ls_shim_time_set(5000000);
}
static uint32_t scan_mid(void) { return g_scanning ? g_scan_lo + (g_scan_hi - g_scan_lo) / 2 : 0; }

static void fresh(void)
{
    fresh_unbanded();
    ls_wf_source_lora_band(902000000u, 928000000u);
}

/* An FM receiver sweeping 150-162 MHz: a flat floor at a tenth of full scale
   and one carrier near the top, which is what scan_paint writes. */
static void fm_sweeping_with_one_carrier(void)
{
    FM.mode = FM_MODE_SCAN;
    FM.scan_bins = 128;
    FM.scan_start_hz = 150000000u;
    FM.scan_stop_hz = 162000000u;
    FM.scan_sweep_ms = 11520;
    for (int i = 0; i < FM.scan_bins; i++) FM.scan_db[i] = 0.10f;
    FM.scan_db[64] = 0.85f;
    g_fm_streaming = true;
}

/* ---- FM's dongle at its full rate ---------------------------------------- */

static struct { bool on; uint32_t lo, hi; int cols, gain, stops, rows, filled; bool done; int why; } g_wide_rtl;
static bool rtl_want(uint32_t lo, uint32_t hi, int cols, int gain)
{ g_wide_rtl.on = true; g_wide_rtl.lo = lo; g_wide_rtl.hi = hi; g_wide_rtl.cols = cols; g_wide_rtl.gain = gain; return true; }
static int rtl_row(ls_wf_rtl_row_t *r)
{
    if (g_wide_rtl.why) { r->note = "RTL-SDR is changing over"; return -1; }
    if (!g_wide_rtl.rows) return 0;
    g_wide_rtl.rows--;
    r->n = g_wide_rtl.cols; r->lo = g_wide_rtl.lo; r->hi = g_wide_rtl.hi; r->row_us = 150000; r->points = 1024; r->done = g_wide_rtl.done;
    r->note = "2.56 MS/s";
    for (int i = 0; i < r->n; i++) r->db[i] = i * 100 >= r->n * g_wide_rtl.filled ? LR_CHIP_WF_EMPTY : i == 20 ? -60.0f : -95.0f + (float)(i % 3);
    return 1;
}
static void rtl_stop(void) { g_wide_rtl.on = false; g_wide_rtl.stops++; }
static int rtl_status(char *b, int n) { return snprintf(b, (size_t)n, "RTL\n"); }
static const ls_wf_rtl_ops_t RTL_OPS = { rtl_want, rtl_row, rtl_stop, rtl_status };
/* FM listening, FALLS opened over it. */
static void over_fm(fm_mode_t mode)
{
    ls_wf_source_rtl_register(NULL);
    fresh();
    memset(&g_wide_rtl, 0, sizeof(g_wide_rtl));
    g_wide_rtl.filled = 100; g_wide_rtl.done = true;
    FM.mode = mode; FM.freq_hz = 162550000; FM.gain_tenths = 297;
    FM.scan_start_hz = 150000000; FM.scan_stop_hz = 162000000;
    g_fm_streaming = true; g_fm_spectrum_ready = true;
    ls_wf_source_rtl_register(&RTL_OPS);
    ls_wf_source_pump();
}

LS_CASE(the_dongle_offers_its_wide_spans_only_with_the_module)
{
    uint32_t s[12];
    over_fm(FM_MODE_LISTEN);
    LS_CHECK(ls_wf_source_live_spans(LS_WF_SRC_FM, s, 12) >= 4);
    LS_EQ_UINT(2400000, s[0]); LS_EQ_UINT(2000000, s[1]); LS_EQ_UINT(1000000, s[2]); LS_EQ_UINT(256000, s[3]);
    g_fm_radio = LS_RSEL_SDR_HACKRF;
    ls_wf_source_live_spans(LS_WF_SRC_FM, s, 12);
    LS_EQ_UINT(256000, s[0]);
    g_fm_radio = LS_RSEL_SDR_RTL;
    ls_wf_source_rtl_register(NULL);
    ls_wf_source_live_spans(LS_WF_SRC_FM, s, 12);
    LS_EQ_UINT(256000, s[0]);
}

LS_CASE(a_wide_live_view_parks_fm_and_going_back_gives_it_the_dongle_as_it_was)
{
    over_fm(FM_MODE_LISTEN);
    LS_CHECK(!g_wide_rtl.on);
    g_radio_asked = "-";
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_LIVE, 161350000, 163750000, NULL));
    ls_wf_source_pump();
    LS_CHECK(g_radio_asked == NULL);
    g_fm_streaming = false; g_fm_spectrum_ready = false;
    LS_CHECK(g_wide_rtl.on);
    LS_EQ_UINT(161350000, g_wide_rtl.lo); LS_EQ_UINT(163750000, g_wide_rtl.hi);
    LS_EQ_INT(500, g_wide_rtl.cols);
    LS_EQ_INT(297, g_wide_rtl.gain);
    const int pushes = g_pushes;
    g_wide_rtl.rows = 1;
    ls_wf_source_pump();
    LS_EQ_INT(pushes + 1, g_pushes);
    LS_EQ_INT(LS_WF_OWNER_FM, g_owner);
    LS_EQ_UINT(2400000, g_feed.span_hz); LS_EQ_UINT(162550000, g_feed.center_hz);
    LS_CHECK(g_feed.scaled);
    LS_CHECK(g_feed.dark > 0);
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    ls_wf_view_t v; uint32_t lo, hi;
    ls_wf_source_get_view(LS_WF_SRC_FM, &v, &lo, &hi);
    LS_EQ_INT(LS_WF_VIEW_LIVE, v); LS_EQ_UINT(2400000, hi - lo);
    LS_EQ_UINT(162550000, FM.freq_hz); LS_EQ_INT(FM_MODE_LISTEN, FM.mode);

    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_LIVE, 162422000, 162678000, NULL));
    ls_wf_source_pump();
    LS_CHECK(!g_wide_rtl.on);
    LS_EQ_INT(1, g_wide_rtl.stops);
    LS_EQ_STR("FM", g_radio_asked);
    LS_EQ_UINT(162550000, FM.freq_hz); LS_EQ_INT(FM_MODE_LISTEN, FM.mode); LS_EQ_INT(297, FM.gain_tenths);
}

LS_CASE(leaving_the_screen_or_taking_another_radio_gives_the_dongle_back)
{
    over_fm(FM_MODE_POCSAG);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_SWEEP, 88000000, 108000000, NULL));
    ls_wf_source_pump();
    LS_CHECK(g_wide_rtl.on); LS_CHECK(g_radio_asked == NULL);
    LS_EQ_INT(FM_MODE_POCSAG, FM.mode);              /* the sweep is not FM's */
    ls_wf_source_rtl_register(NULL);
    ls_wf_source_release();
    LS_CHECK(!g_wide_rtl.on); LS_EQ_STR("FM", g_radio_asked); LS_EQ_INT(FM_MODE_POCSAG, FM.mode); LS_EQ_UINT(162550000, FM.freq_hz);

    over_fm(FM_MODE_LISTEN);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_SWEEP, 88000000, 108000000, NULL));
    ls_wf_source_pump();
    LS_CHECK(ls_wf_source_start(LS_WF_SRC_P25));      /* P25 has asked for itself: FM must not after it */
    ls_wf_source_pump();
    LS_CHECK(!g_wide_rtl.on); LS_EQ_STR("P25", g_radio_asked);
    ls_wf_source_rtl_register(NULL);
}

LS_CASE(a_receiver_that_was_sweeping_is_swept_for_and_live_ends_its_mode)
{
    over_fm(FM_MODE_SCAN);
    LS_CHECK(g_wide_rtl.on);
    LS_EQ_UINT(150000000, g_wide_rtl.lo); LS_EQ_UINT(162000000, g_wide_rtl.hi);
    ls_wf_view_t v; uint32_t lo, hi;
    ls_wf_source_get_view(LS_WF_SRC_FM, &v, &lo, &hi);
    LS_EQ_INT(LS_WF_VIEW_SWEEP, v);
    /* FM has not let go yet and takes no mode: the choice holds all the same. */
    g_slow_mode = true;
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_LIVE, 162422000, 162678000, NULL));
    ls_wf_source_pump();
    LS_CHECK(!g_wide_rtl.on); LS_EQ_STR("FM", g_radio_asked); LS_CHECK(g_fm_mode_asked != FM_MODE_SCAN);
    ls_wf_source_get_view(LS_WF_SRC_FM, &v, &lo, &hi);
    LS_EQ_INT(LS_WF_VIEW_LIVE, v);
    g_slow_mode = false; g_landing = -1;
    ls_wf_source_rtl_register(NULL);
}

LS_CASE(the_first_pass_is_scaled_on_what_is_filled)
{
    over_fm(FM_MODE_LISTEN);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_SWEEP, 24000000, 1766000000, NULL));
    g_wide_rtl.rows = 1; g_wide_rtl.done = false; g_wide_rtl.filled = 10;
    const int previews = g_previews, pushes = g_pushes;
    ls_wf_source_pump();
    LS_EQ_INT(previews + 1, g_previews); LS_EQ_INT(pushes, g_pushes);
    /* The same noise in a whole row stands as high as it did in the tenth. */
    g_wide_rtl.rows = 1; g_wide_rtl.done = true; g_wide_rtl.filled = 40;
    ls_wf_source_pump();
    LS_EQ_INT(pushes + 1, g_pushes);
    LS_CHECK_MSG(g_row[30] > 0.05f && g_row[30] < 0.3f, "the ground at %.2f", g_row[30]);
    LS_CHECK(g_row[20] > 0.6f);
    LS_NEAR(0, g_row[300], 1e-6);
    ls_wf_source_rtl_register(NULL);
}

LS_CASE(zoom_asks_the_dongle_for_less_of_the_band)
{
    over_fm(FM_MODE_LISTEN);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_LIVE, 161350000, 163750000, NULL));
    ls_wf_source_pump();
    LS_CHECK(ls_wf_source_zoom(LS_WF_OWNER_FM, 4, 162400000));
    ls_wf_source_pump();
    LS_EQ_UINT(600000, g_wide_rtl.hi - g_wide_rtl.lo); LS_EQ_UINT(162100000, g_wide_rtl.lo);
    LS_CHECK(ls_wf_source_zoom(LS_WF_OWNER_FM, 32, 162400000));
    LS_CHECK(ls_wf_source_zoom(LS_WF_OWNER_FM, 1, 0));
    ls_wf_source_pump();
    LS_EQ_UINT(2400000, g_wide_rtl.hi - g_wide_rtl.lo);
    g_wide_rtl.why = 1;
    ls_wf_source_pump();
    LS_EQ_INT(LS_WF_IDLE_STARTING, ls_wf_source_idle()); LS_EQ_STR("RTL-SDR is changing over", ls_wf_source_idle_reason());
    ls_wf_source_listen();                            /* MODE: to hear it */
    ls_wf_source_pump();
    LS_CHECK(!g_wide_rtl.on); LS_EQ_STR("FM", g_radio_asked);
    ls_wf_source_rtl_register(NULL);
}

/* ---- FM ---------------------------------------------------------- */

LS_CASE(an_fm_sweep_row_carries_its_carrier_rather_than_a_solid_block)
{
    /* "FM does not work at all in waterfalls." scan_db is 0..1 on
       FM_SCAN_FLOOR_DB..FM_SCAN_TOP_DB, and the pump read it as dBFS on
       -100..-30, so every bin came out as (x + 100) / 70 > 1.4 and was
       clamped to full scale. This is the row that went to the widget. */
    fresh();
    fm_sweeping_with_one_carrier();
    FM.scan_sweeps = 4;

    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump();
    /* The first look notes the count and claims; what was already in
       scan_db was measured before anyone was watching. */
    LS_EQ_INT(0, g_pushes);
    LS_EQ_INT(LS_WF_OWNER_FM, g_owner);

    FM.scan_sweeps++;
    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
    LS_EQ_INT(128, g_row_n);

    int full = 0;
    for (int i = 0; i < g_row_n; i++) if (g_row[i] >= 0.999f) full++;
    LS_CHECK_MSG(full == 0, "%d of %d bins at full scale - the band was "
                 "drawn as a solid block", full, g_row_n);
    LS_NEAR(g_row[64], 0.85, 1e-6);
    LS_NEAR(g_row[10], 0.10, 1e-6);
    LS_NEAR(g_feed.floor_db, FM_SCAN_FLOOR_DB, 1e-6);
    LS_NEAR(g_feed.top_db, FM_SCAN_TOP_DB, 1e-6);

    /* A sweep that has not finished is not a new row. */
    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
}

LS_CASE(fm_decoding_pocsag_is_not_a_spectrum_whatever_it_swept_before)
{

    fresh();
    fm_sweeping_with_one_carrier();
    FM.mode = FM_MODE_POCSAG;
    FM.scan_sweeps = 7;

    ls_wf_source_pump();
    LS_EQ_STR("none", ls_wf_source_name());

    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump();
    FM.scan_sweeps++;
    ls_wf_source_pump();
    LS_EQ_INT(0, g_pushes);
    LS_EQ_INT(LS_WF_OWNER_NONE, g_owner);
    LS_EQ_STR("none", ls_wf_source_name());
}

LS_CASE(an_fm_receiver_that_has_stopped_is_not_a_spectrum)
{
    /* Stopped in SCAN mode - another app took the dongle - is leftovers too. */
    fresh();
    fm_sweeping_with_one_carrier();
    g_fm_streaming = false;
    g_p25_streaming=false;
    g_p25_ready=false;
    g_field_ready=false;
    FM.scan_sweeps = 3;

    ls_wf_source_pump();
    FM.scan_sweeps++;
    ls_wf_source_pump();
    LS_EQ_INT(0, g_pushes);
    LS_EQ_STR("none", ls_wf_source_name());
}

LS_CASE(picking_fm_asks_for_the_receiver_without_forcing_sweep)
{
    fresh();
    LS_CHECK(ls_wf_source_start(LS_WF_SRC_FM));
    LS_EQ_STR("FM", g_radio_asked);
    LS_CHECK(g_fm_mode_asked != FM_MODE_SCAN);
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
}

LS_CASE(fm_live_waterfall_does_not_start_a_sweep)
{
    fresh();
    FM.mode = FM_MODE_WFM;
    g_fm_streaming = true;
    g_fm_spectrum_ready = true;
    LS_CHECK(ls_wf_source_start(LS_WF_SRC_FM));
    LS_EQ_INT(-1, g_fm_mode_asked);
    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
    LS_EQ_STR("live IQ", g_feed.note);
    LS_EQ_UINT(256000, g_feed.span_hz);
    LS_EQ_UINT(100000000, g_feed.center_hz);
    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
    g_fm_spectrum_ready = false;
}

LS_CASE(fm_first_sweep_reports_progress_only_while_receiving)
{
    fresh();
    fm_sweeping_with_one_carrier();
    FM.scan_tunes = 20;
    FM.scan_idx = 5;
    const int previews = g_previews;
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump();
    LS_EQ_STR("FM sweeping: 25% (5/20)", ls_wf_source_progress());
    LS_EQ_INT(0, g_pushes);
    LS_EQ_INT(previews + 1, g_previews);
    g_fm_streaming = false;
    g_p25_streaming=false;
    g_p25_ready=false;
    g_field_ready=false;
    LS_CHECK(ls_wf_source_progress() == NULL);
}

/* ---- the mesh's lease -------------------------------------------- */

LS_CASE(a_hold_asked_for_before_the_mesh_parks_is_still_given_back)
{

    fresh();
    g_mesh_parks = false;

    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_CHECK(g_hold_asked);
    LS_EQ_INT(0, g_begins);

    ls_wf_source_select(LS_WF_SRC_P25);
    ls_wf_source_pump();
    LS_CHECK_MSG(!g_hold_asked, "the mesh was asked to park and never told "
                 "it could stop");
}

LS_CASE(a_receiver_left_on_the_chip_gives_it_to_the_sweep)
{
    /* P25 on the LR2021 in the background: the sweep asks, and starts once
       P25 has let go. */
    fresh();
    g_fsk = g_bg = true;
    g_mesh_parks = false;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_CHECK(g_hold_asked);
    LS_EQ_INT(0, g_begins);

    g_fsk = g_bg = false;
    g_mesh_parks = true;
    ls_wf_source_pump();
    LS_EQ_INT(1, g_begins);
    LS_EQ_INT(LS_WF_OWNER_LORA, g_owner);
    LS_CHECK(ls_wf_source_yield_lr_sweep());
    LS_CHECK(!g_hold_asked);
}

LS_CASE(an_fsk_session_of_the_sweeps_own_kind_still_keeps_it_off)
{
    fresh();
    g_fsk = true;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_CHECK(!g_hold_asked);
    LS_EQ_INT(0, g_begins);
}

LS_CASE(leaving_before_the_background_receiver_let_go_still_gives_the_hold_back)
{
    fresh();
    g_fsk = g_bg = true;
    g_mesh_parks = false;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_CHECK(g_hold_asked);

    ls_wf_source_select(LS_WF_SRC_P25);
    ls_wf_source_pump();
    LS_CHECK_MSG(!g_hold_asked, "the background receiver would wait on a hold "
                 "nobody gives back");
}

/* ---- a band change ----------------------------------------------- */

LS_CASE(a_lora_band_change_retunes_in_place_and_restarts_the_picture_once)
{

    fresh();
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_EQ_INT(1, g_begins);
    LS_EQ_INT(1, g_pushes);
    LS_EQ_UINT(902000000u, g_scan_lo);

    const int nones = g_claims_none;
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_LORA, 0));      /* mesh watch */
    LS_EQ_INT(0, g_ends);
    LS_EQ_INT(nones + 1, g_claims_none);
    LS_CHECK(g_hold_asked);

    ls_wf_source_pump();
    LS_EQ_INT(0, g_ends);
    LS_EQ_INT(1, g_begins);
    LS_EQ_INT(1, g_retunes);
    LS_EQ_UINT(909500000u, g_scan_lo);
    LS_EQ_UINT(911500000u, g_scan_hi);
    LS_EQ_INT(LS_WF_OWNER_LORA, g_owner);
    LS_EQ_INT(2, g_pushes);
    LS_EQ_UINT(2000000u, g_feed.span_hz);
    LS_EQ_INT(nones + 1, g_claims_none);

    /* And the same band on the next frame is nothing at all. */
    ls_wf_source_pump();
    LS_EQ_INT(1, g_retunes);
    LS_EQ_INT(3, g_pushes);
}

/* ---- and a row built over several passes ------------------ */

LS_CASE(a_wide_band_row_goes_in_once_every_look_is_in)
{
    /* Full range is 26 passes a row. Here four, a frame apart: the source is
       working the whole time - claimed, so the widget says it is waiting and
       not that there is no receiver - and pushes one row, carrying how long
       it took, when the last look is in. */
    fresh();
    g_looks = 4;
    ls_wf_source_select(LS_WF_SRC_LORA);
    for (int p = 0; p < 3; p++) {
        ls_wf_source_pump();
        ls_shim_time_advance(100000);
    }
    LS_EQ_INT(0, g_pushes);
    LS_EQ_INT(LS_WF_OWNER_LORA, g_owner);
    LS_EQ_STR("LR SWEEP", ls_wf_source_name());

    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
    LS_EQ_INT(250, g_row_n);
    LS_EQ_UINT(300u, g_feed.period_ms);
}

LS_CASE(an_lr2021_takes_the_band_whole_and_says_what_it_can_miss)
{
    fresh();
    g_lr = g_wide_chip = g_quiet = true;
    ls_wf_source_lr_chip(true);
    uint32_t last_ms;
    uint32_t base = ls_wf_source_visits(&last_ms);
    ls_wf_source_select(LS_WF_SRC_LORA);
    for (int i = 0; i < 40; i++) { ls_shim_time_set(5000000 + i * 90000); ls_wf_source_pump(); }
    LS_EQ_INT(LS_WF_OWNER_LORA, g_owner);
    LS_EQ_INT(500, g_row_n);
    LS_CHECK(!g_feed.over_floor && g_feed.span_hz == 26000000u);
    uint32_t pts, per;
    LS_CHECK(ls_wf_source_detail(&pts, &per) && pts == 2000 && per == 13000);
    LS_EQ_STR(g_feed.note, "FFT; bursts under 40 ms can be missed");
    LS_EQ_UINT(120, ls_wf_source_visits(&last_ms) - base);
    LS_EQ_UINT(8510, last_ms);
    const float dark = g_feed.dark / 255.f;
    /* The colours begin 1 dB under the noise, which is then just not black. */
    const float db = 1 / (g_feed.top_db - g_feed.floor_db), noise = dark + 1.3f * db;
    LS_CHECK_MSG(dark > 0.1f && dark < 0.3f && g_row[250] >= dark && g_row[250] <= noise, "dark %.3f, noise %.3f, 1 dB %.3f", dark, g_row[250], db);
    g_quiet = false;
    ls_wf_source_pump();
    LS_CHECK_MSG(g_row[250] > 0.95f && g_row[100] <= noise, "%.3f %.3f", g_row[250], g_row[100]);      /* a burst stands over its own floor */
    ls_wf_source_release();
    LS_CHECK(!g_wide_asked && !g_scanning);                  /* the next sweep is in dBm again */
    /* A chip that refuses is swept, a point to two pixels. */
    fresh();
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_EQ_INT(250, g_row_n);
    LS_CHECK(ls_wf_source_detail(&pts, &per) && pts == 250);
}

LS_CASE(an_fm_row_tells_the_waterfall_how_long_a_sweep_takes)
{
    fresh();
    fm_sweeping_with_one_carrier();
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump();
    FM.scan_sweeps++;
    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
    LS_EQ_UINT(11520u, g_feed.period_ms);
}

LS_CASE(fm_band_presets_tune_without_starting_a_sweep)
{
    fresh();
    FM.mode = FM_MODE_WFM;
    FM.freq_hz = 155000000;
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, 1));
    LS_EQ_UINT(98000000, FM.freq_hz);
    LS_EQ_INT(FM_MODE_WFM, FM.mode);
    LS_EQ_INT(0, g_scan_restarts);
    LS_EQ_STR("FM bcast", ls_wf_preset_current(LS_WF_SRC_FM));
}

/* BAND NAMES THE BAND THE DIAL IS IN.

   The FM screen's BAND key reads ls_wf_preset_current. It used to name the
   sweep's range whatever the dial did, and the range boots as VHF land, so a
   receiver on 103.3 MHz in WFM said "VHF land". Listening, it now names the
   band the dial is in, preferring the range BAND last chose where that holds
   the dial; sweeping, it is still the range being swept. */
LS_CASE(fm_band_label_follows_the_tuned_frequency)
{
    fresh();
    FM.mode = FM_MODE_WFM;
    FM.scan_start_hz = 150000000u;   /* the boot default (app_fm.c) */
    FM.scan_stop_hz = 162000000u;
    FM.freq_hz = 103300000u;
    LS_EQ_STR("FM bcast", ls_wf_preset_current(LS_WF_SRC_FM));
    /* Each way the dial moves - a step, a seek, a typed frequency - lands in
       FM.freq_hz, and the face is read from it on every draw. */
    FM.freq_hz = 88000000u;
    LS_EQ_STR("FM bcast", ls_wf_preset_current(LS_WF_SRC_FM));
    FM.freq_hz = 107900000u;
    LS_EQ_STR("FM bcast", ls_wf_preset_current(LS_WF_SRC_FM));
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 155000000u;
    LS_EQ_STR("VHF land", ls_wf_preset_current(LS_WF_SRC_FM));
    FM.mode = FM_MODE_AM;
    FM.freq_hz = 127500000u;
    LS_EQ_STR("Air AM", ls_wf_preset_current(LS_WF_SRC_FM));
    /* Outside every band on the list, it says so rather than name one. */
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 200000000u;
    LS_EQ_STR("no band", ls_wf_preset_current(LS_WF_SRC_FM));
    /* Where two bands hold the dial, the one BAND chose wins. */
    FM.freq_hz = 157000000u;
    LS_EQ_STR("VHF land", ls_wf_preset_current(LS_WF_SRC_FM));
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, 4));          /* marine */
    LS_EQ_UINT(157000000u, FM.freq_hz);
    LS_EQ_STR("marine", ls_wf_preset_current(LS_WF_SRC_FM));
    /* Sweeping, the face is the span being swept, wherever the dial was. */
    FM.mode = FM_MODE_SCAN;
    FM.freq_hz = 103300000u;
    LS_EQ_STR("marine", ls_wf_preset_current(LS_WF_SRC_FM));
}

LS_CASE(fm_band_presets_keep_an_in_band_frequency)
{
    fresh();
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 155000000;
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, 0));
    LS_EQ_UINT(155000000, FM.freq_hz);
    LS_EQ_INT(FM_MODE_LISTEN, FM.mode);
    LS_EQ_INT(0, g_scan_restarts);
}

/* From every mode to every BAND entry: the dial stands in it at once, a single
   channel exactly, and nothing is left over that moves the dial later. */
LS_CASE(every_band_from_every_mode_tunes_there_and_only_once)
{
    static const int modes[] = { FM_MODE_LISTEN, FM_MODE_SCAN, FM_MODE_POCSAG, FM_MODE_ACARS, FM_MODE_FLEX, FM_MODE_WFM, FM_MODE_AM, FM_MODE_SAME, FM_MODE_APRS, FM_MODE_AIS };
    const int n = ls_wf_preset_count(LS_WF_SRC_FM);
    LS_EQ_INT(18, n);
    for (int slow = 0; slow < 2; slow++)
        for (int locked = 0; locked < 2; locked++)
            for (unsigned m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
                for (int demod = 0; demod < (modes[m] == FM_MODE_AM ? FM_HF_DEMOD_COUNT : 1); demod++)
                    for (int i = 0; i < n; i++) {
                        fresh();
                        g_slow_mode = false; g_landing = -1; g_demod = demod;
                        FM.mode = modes[m];
                        FM.freq_hz = 159000000u;
                        lakeshark_fm_frequency_lock(locked != 0);
                        g_slow_mode = slow != 0;
                        LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, i));
                        const uint32_t hz = FM.freq_hz;
                        /* The lock is still on, and on the new carrier. */
                        LS_EQ_INT(locked, lakeshark_fm_frequency_locked());
                        if (locked && i >= 11) LS_EQ_UINT(hz, lakeshark_fm_frequency_lock_hz());
                        if (locked && i < 11 && modes[m] != FM_MODE_SCAN) LS_EQ_UINT(hz, lakeshark_fm_frequency_lock_hz());
                        lakeshark_fm_frequency_lock(false);
                        LS_CHECK(FM.scan_stop_hz > FM.scan_start_hz || !FM.scan_stop_hz);
                        if (i >= 11) LS_EQ_INT(0, g_scan_restarts);
                        if (i >= 11) LS_EQ_UINT(162400000u + (uint32_t)(i - 11) * 25000u, hz);
                        else if (modes[m] != FM_MODE_SCAN) LS_CHECK(hz >= FM.scan_start_hz && hz <= FM.scan_stop_hz);
                        if (g_landing >= 0) { FM.mode = g_landing; g_landing = -1; }
                        g_slow_mode = false;
                        if (i >= 11) LS_EQ_INT(FM_MODE_LISTEN, FM.mode);
                        /* The dial goes elsewhere, a waterfall opens: it stays there. */
                        FM.freq_hz = 146520000u;
                        ls_wf_source_select(LS_WF_SRC_FM);
                        ls_wf_source_pump(); ls_wf_source_pump();
                        LS_EQ_UINT(146520000u, FM.freq_hz);
                    }
    g_demod = 0;
}

LS_CASE(a_band_brings_its_own_mode)
{
    static const struct { int from, demod, band, to; } T[] = {
        { FM_MODE_LISTEN, 0, 1, FM_MODE_WFM }, { FM_MODE_AM, FM_HF_USB, 1, FM_MODE_WFM },
        { FM_MODE_LISTEN, 0, 2, FM_MODE_AM }, { FM_MODE_WFM, 0, 9, FM_MODE_AM }, { FM_MODE_WFM, 0, 5, FM_MODE_LISTEN },
        { FM_MODE_AM, FM_HF_AM, 4, FM_MODE_LISTEN },
        { FM_MODE_AM, FM_HF_USB, 3, FM_MODE_AM },               /* sideband on 2 m is meant */
        { FM_MODE_AIS, 0, 0, FM_MODE_LISTEN }, { FM_MODE_AIS, 0, 1, FM_MODE_WFM },      /* AIS hears its two channels only: a band ends it */
        { FM_MODE_POCSAG, 0, 7, FM_MODE_POCSAG }, { FM_MODE_SCAN, 0, 1, FM_MODE_SCAN },
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        fresh();
        FM.mode = T[i].from; g_demod = T[i].demod; FM.freq_hz = 159000000u;
        LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, T[i].band));
        LS_EQ_INT(T[i].to, FM.mode);
        if (T[i].to == FM_MODE_AM) LS_EQ_INT(T[i].from == FM_MODE_AM ? T[i].demod : FM_HF_AM, g_demod);
    }
    g_demod = 0;
}

LS_CASE(fm_sweep_is_separate_from_band_selection)
{
    fresh();
    FM.mode = FM_MODE_AM;
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, 5));
    FM.mode = FM_MODE_AM;
    ls_wf_fm_sweep(true);
    LS_EQ_INT(FM_MODE_SCAN, FM.mode);
    LS_EQ_INT(1, g_scan_restarts);
    LS_EQ_UINT(450000000, FM.scan_start_hz);
    LS_EQ_UINT(470000000, FM.scan_stop_hz);
    ls_wf_fm_sweep(false);
    LS_EQ_INT(FM_MODE_AM, FM.mode);
    LS_EQ_INT(1, g_scan_restarts);
}

LS_CASE(a_locked_custom_frequency_is_the_center_of_the_next_sweep)
{
    fresh();
    FM.mode = FM_MODE_LISTEN;
    FM.freq_hz = 433920000u;
    FM.scan_start_hz = 150000000u;
    FM.scan_stop_hz = 162000000u;
    lakeshark_fm_frequency_lock(true);
    ls_wf_fm_sweep(true);
    LS_EQ_INT(FM_MODE_SCAN, FM.mode);
    LS_EQ_UINT(427920000u, FM.scan_start_hz);
    LS_EQ_UINT(439920000u, FM.scan_stop_hz);
    LS_EQ_UINT(433920000u, lakeshark_fm_frequency_lock_hz());
}

LS_CASE(am_presets_keep_live_mode_and_publish_the_selected_range)
{
    fresh();
    FM.mode = FM_MODE_AM;
    const uint32_t low[] = {225000000, 26965000, 29000000};
    const uint32_t high[] = {400000000, 27405000, 29200000};
    for (int i = 0; i < 3; ++i) {
        FM.freq_hz = 127500000;
        LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM, 8 + i));
        LS_EQ_INT(FM_MODE_AM, FM.mode);
        LS_EQ_UINT(low[i], FM.scan_start_hz);
        LS_EQ_UINT(high[i], FM.scan_stop_hz);
        LS_EQ_UINT(low[i] + (high[i] - low[i]) / 2, FM.freq_hz);
        LS_EQ_INT(0, g_scan_restarts);
    }
    LS_EQ_STR("26.965-27.405", ls_wf_preset_detail(LS_WF_SRC_FM, 9));
    /* A NOAA channel is one frequency, not 162.400-162.400. */
    LS_EQ_STR("162.400 MHz", ls_wf_preset_detail(LS_WF_SRC_FM, 11));
}

static ls_wf_tune_fn test_tuner;
void ls_wf_set_tuner(ls_wf_tune_fn fn){test_tuner=fn;}
static ls_wf_zoom_fn test_zoomer;
static unsigned g_fm_zoom = 1; static uint32_t g_fm_zoom_hz; static int g_zoom_drops;
void ls_wf_set_zoomer(ls_wf_zoom_fn fn){test_zoomer=fn;}
void ls_wf_zoom_drop(void){g_zoom_drops++;}
int ls_wf_plot_px(void) { return 500; }
bool fm_spectrum_zoom(unsigned f, uint32_t hz){g_fm_zoom=f;g_fm_zoom_hz=hz;return true;}
unsigned fm_spectrum_zoom_factor(void){return g_fm_zoom;}
void scan_engine_stop(void){g_scan_stops++;}
void lakeshark_p25_set_freq(uint32_t hz){g_p25_tuned=hz;}
void ls_field_snapshot(ls_field_state_t *out){memset(out,0,sizeof(*out));out->ready=g_field_ready;}
bool ls_field_configure(const ls_lora_cfg_t *cfg){g_field_frequency=cfg->freq_hz;return true;}
bool ls_field_mode(ls_lab_mode_t mode){return true;}
bool ls_field_direct(bool on){g_field_direct=on;return true;}
bool ls_field_direct_falls(bool on) { ++g_radio_calls; return ls_field_direct(on); }

LS_CASE(marker_tune_stops_fm_sweep_and_uses_mark_frequency)
{
    fresh();g_fm_streaming=true;
    FM.mode=FM_MODE_LISTEN;ls_wf_fm_sweep(true);
    ls_wf_source_select(LS_WF_SRC_FM);ls_wf_source_pump();
    LS_CHECK(test_tuner!=NULL);
    LS_CHECK(test_tuner(LS_WF_OWNER_FM,155000000));
    LS_EQ_INT(FM.mode,FM_MODE_LISTEN);
    LS_EQ_INT(FM.freq_hz,155000000);
    g_fm_streaming=false;
    LS_CHECK(!test_tuner(LS_WF_OWNER_FM,152600000));
    LS_EQ_INT(FM.freq_hz,155000000);
    LS_CHECK(!test_tuner(LS_WF_OWNER_USER,155000000));
}

static const char *tune_reason;
void ls_wf_tune_reason(const char *reason) { tune_reason=reason; }
LS_CASE(locked_marker_is_a_manual_tune_across_fm_bands)
{
    fresh(); g_fm_streaming=true; FM.mode=FM_MODE_LISTEN;
    ls_wf_source_select(LS_WF_SRC_FM); ls_wf_source_pump();
    uint32_t frequencies[]={33940000,91000000,155000000,433920000};
    for (int i=0;i<4;++i) {
        lakeshark_fm_frequency_lock(true);
        LS_CHECK(test_tuner(LS_WF_OWNER_FM,frequencies[i]));
        LS_EQ_UINT(FM.freq_hz,frequencies[i]);
        LS_EQ_UINT(lakeshark_fm_frequency_lock_hz(),frequencies[i]);
    }
    /* HF: the dongle takes it by direct sampling or the V4's upconverter. */
    LS_CHECK(test_tuner(LS_WF_OWNER_FM,700000));
    LS_EQ_UINT(FM.freq_hz,700000);
    LS_CHECK(!test_tuner(LS_WF_OWNER_FM,400000));
    LS_EQ_STR(tune_reason,"outside 0.5-1766 MHz");
    g_fm_streaming=false;
    LS_CHECK(!test_tuner(LS_WF_OWNER_FM,91000000));
    LS_EQ_STR(tune_reason,"receiver not running");
    LS_EQ_UINT(lakeshark_fm_frequency_lock_hz(),700000);
}

LS_CASE(fm_live_view_zooms_from_its_iq_and_lets_go_for_a_sweep)
{
    fresh(); g_fm_streaming=true; FM.mode=FM_MODE_LISTEN;
    ls_wf_source_select(LS_WF_SRC_FM); ls_wf_source_pump();
    LS_CHECK(test_zoomer!=NULL);
    LS_CHECK(test_zoomer(LS_WF_OWNER_FM,8,154800000));
    LS_EQ_UINT(8,g_fm_zoom); LS_EQ_UINT(154800000,g_fm_zoom_hz);
    LS_CHECK(test_zoomer(LS_WF_OWNER_P25,8,154800000));
    /* Given back when the picture is not P25's. */
    g_zoom_drops=0; ls_wf_source_pump();
    LS_EQ_UINT(1,g_p25_zoom); LS_CHECK(g_zoom_drops>0);
    /* A sweep has no IQ of one place to zoom: the zoom is given back. */
    g_zoom_drops=0; FM.mode=FM_MODE_SCAN; ls_wf_source_pump();
    LS_EQ_UINT(1,g_fm_zoom); LS_CHECK(g_zoom_drops>0);
    LS_CHECK(!test_zoomer(LS_WF_OWNER_FM,4,154800000));
    LS_CHECK(test_zoomer(LS_WF_OWNER_FM,1,0));
    FM.mode=FM_MODE_LISTEN;
}

static int g_labs_handoffs;
bool ls_scr_labs_tune_marker(uint32_t hz)
{
    g_labs_handoffs++; g_field_frequency = hz;
    ls_wf_source_release();
    return true;
}
LS_CASE(marker_tune_routes_p25_and_lora_to_their_receivers)
{
    fresh();ls_wf_source_pump();g_p25_streaming=true;
    LS_CHECK(test_tuner(LS_WF_OWNER_P25,155000000));LS_EQ_INT(g_p25_tuned,155000000);
    LS_CHECK(!test_tuner(LS_WF_OWNER_P25,1000000));
    ls_wf_source_select(LS_WF_SRC_LORA); ls_wf_source_pump();
    int handoffs = g_labs_handoffs;
    LS_CHECK(!g_field_ready);
    LS_CHECK(test_tuner(LS_WF_OWNER_LORA,915000000));
    LS_EQ_INT(g_labs_handoffs, handoffs + 1);
    LS_EQ_INT(g_field_frequency,915000000);
    LS_CHECK(!g_scanning); LS_CHECK(!g_hold_asked); LS_CHECK(!g_field_direct);
    LS_CHECK(!test_tuner(LS_WF_OWNER_LORA,1000000000));
    g_caps = LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5;
    ls_wf_source_lora_band(1570000000,1581000000);
    ls_wf_source_pump(); LS_CHECK(test_tuner == NULL);
}
LS_CASE(reselecting_fm_preserves_a_running_sweep)
{
    fresh(); fm_sweeping_with_one_carrier();
    LS_CHECK(ls_wf_source_start(LS_WF_SRC_FM));
    LS_EQ_INT(FM_MODE_SCAN, FM.mode); LS_EQ_INT(-1, g_fm_mode_asked);
}
LS_CASE(locked_marker_leaves_sweep_and_stops_scanner)
{
    fresh(); fm_sweeping_with_one_carrier(); FM.freq_hz=155000000;
    lakeshark_fm_frequency_lock(true); ls_wf_source_pump();
    LS_CHECK(test_tuner(LS_WF_OWNER_FM,156000000));
    LS_EQ_INT(FM_MODE_LISTEN,FM.mode); LS_CHECK(g_scan_stops>0);
    LS_EQ_UINT(156000000,FM.freq_hz);
    LS_EQ_UINT(156000000,lakeshark_fm_frequency_lock_hz());
}
LS_CASE(a_waiting_waterfall_cannot_end_another_owners_scan)
{
    fresh(); g_mesh_parks = false;
    ls_wf_source_select(LS_WF_SRC_LORA); ls_wf_source_pump();
    LS_CHECK(g_hold_asked);
    g_scanning = true; g_mesh_parks = true;
    ls_wf_source_pump(); ls_wf_source_pump();
    LS_EQ_INT(LS_WF_IDLE_BUSY, ls_wf_source_idle());
    LS_EQ_INT(g_begins, 0); LS_EQ_INT(g_retunes, 0);
    ls_wf_source_release(); LS_CHECK(g_scanning); LS_EQ_INT(g_ends, 0);
    LS_CHECK(!g_hold_asked);
}

LS_CASE(lora_bands_past_960_mhz_are_offered_only_to_a_part_that_sweeps_there)
{
    fresh();
    LS_EQ_INT(6, ls_wf_preset_count(LS_WF_SRC_LORA));
    LS_EQ_STR("full range", ls_wf_preset_label(LS_WF_SRC_LORA, 5));
    LS_EQ_STR("", ls_wf_preset_label(LS_WF_SRC_LORA, 6));
    LS_CHECK(!ls_wf_preset_apply(LS_WF_SRC_LORA, 9));
    ls_wf_source_lora_band(1616000000u, 1626500000u);          /* refused */
    uint32_t lo = 0, hi = 0;
    ls_wf_source_lora_band_get(&lo, &hi);
    LS_EQ_UINT(902000000u, lo);

    /* An LR2012/LR2022: the LF input to 1100 MHz and nothing above. */
    g_caps = LS_LORA_CAP_RX_WIDE;
    LS_EQ_INT(8, ls_wf_preset_count(LS_WF_SRC_LORA));
    LS_EQ_STR("aviation", ls_wf_preset_label(LS_WF_SRC_LORA, 6));
    LS_EQ_STR("960-1100", ls_wf_preset_detail(LS_WF_SRC_LORA, 6));

    /* An LR2021: the HF input too. */
    g_caps = LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5;
    LS_EQ_INT(12, ls_wf_preset_count(LS_WF_SRC_LORA));
    LS_EQ_STR("Iridium", ls_wf_preset_label(LS_WF_SRC_LORA, 9));
    LS_EQ_STR("1616.0-1626.5", ls_wf_preset_detail(LS_WF_SRC_LORA, 9));
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_LORA, 9));
    ls_wf_source_lora_band_get(&lo, &hi);
    LS_EQ_UINT(1616000000u, lo);
    LS_EQ_UINT(1626500000u, hi);
    LS_EQ_STR("Iridium", ls_wf_preset_current(LS_WF_SRC_LORA));
    /* A band across the gap between the inputs is never taken. */
    ls_wf_source_lora_band(1000000000u, 1600000000u);
    ls_wf_source_lora_band_get(&lo, &hi);
    LS_EQ_UINT(1616000000u, lo);

    /* The measured reach adds its bands after the others, which keep their
       places: airband below 150 MHz and the 1.1-1.5 GHz stretch. */
    g_caps = LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5 | LS_LORA_CAP_RX_EXT;
    LS_EQ_INT(18, ls_wf_preset_count(LS_WF_SRC_LORA));
    LS_EQ_STR("Iridium", ls_wf_preset_label(LS_WF_SRC_LORA, 9));
    LS_EQ_STR("airband", ls_wf_preset_label(LS_WF_SRC_LORA, 12));
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_LORA, 12));
    ls_wf_source_lora_band_get(&lo, &hi);
    LS_EQ_UINT(108000000u, lo);
    LS_EQ_UINT(137000000u, hi);
}

LS_CASE(p25_retunes_and_span_changes_restart_history)
{
    fresh();
    g_p25_streaming = g_p25_ready = true;
    g_p25_snap = (p25_spectrum_snapshot_t){
        .center_hz = 851000000, .span_hz = 240000, .sequence = 1,
    };
    ls_wf_source_select(LS_WF_SRC_P25);
    ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes);
    int clears = g_claims_none;
    g_p25_snap.sequence++;
    ls_wf_source_pump();
    LS_EQ_INT(clears, g_claims_none);
    g_p25_snap.center_hz += 1500000;
    g_p25_snap.following_voice = true;
    g_p25_snap.sequence++;
    ls_wf_source_pump();
    LS_EQ_INT(clears + 1, g_claims_none);
    LS_EQ_UINT(g_p25_snap.center_hz, g_feed.center_hz);
    g_p25_snap.span_hz *= 2;
    g_p25_snap.sequence++;
    ls_wf_source_pump();
    LS_EQ_INT(clears + 2, g_claims_none);
    LS_EQ_INT(4, g_pushes);
}
LS_CASE(auto_controls_follow_the_running_source_without_starting_it)
{
    fresh();
    LS_EQ_INT(LS_WF_SRC_AUTO, ls_wf_source_get());
    fm_sweeping_with_one_carrier();
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    LS_EQ_INT(FM_MODE_SCAN, FM.mode);
    LS_CHECK(ls_wf_preset_count(ls_wf_source_get()) > 0);
    LS_CHECK(g_radio_asked == NULL);
    g_p25_streaming = true;
    LS_EQ_INT(LS_WF_SRC_P25, ls_wf_source_get());
    g_p25_streaming = false;
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    ls_wf_source_select(LS_WF_SRC_LORA);
    LS_EQ_INT(LS_WF_SRC_LORA, ls_wf_source_get());
}

LS_CASE(lr_only_nfm_waits_for_fm_owner)
{
    fresh(); g_lr = true; g_fm_radio = LS_RSEL_LORA; FM.freq_hz = 152600000;
    ls_wf_source_select(LS_WF_SRC_FM); ls_wf_source_pump();
    LS_EQ_UINT(0, g_iq_hz); LS_EQ_INT(0, g_iq_starts);
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    LS_EQ_INT(0, g_begins);
    FM.lr_iq_active = true; lr_spec_begin(FM.freq_hz);
    ls_wf_source_pump(); LS_EQ_INT(0, g_iq_starts);
    ls_wf_source_release(); LS_EQ_INT(0, g_iq_stops);
    LS_EQ_UINT(FM.freq_hz, lr_spec_center());
}
LS_CASE(lr_narrow_band_is_iq_wide_band_is_sweep)
{
    fresh(); g_lr = true;
    ls_wf_source_lora_band(433857500, 433982500); ls_wf_source_pump();
    LS_EQ_UINT(433920000, g_iq_hz); LS_EQ_INT(0, g_begins);
    ls_wf_source_lora_band(433000000, 434000000); ls_wf_source_pump();
    LS_EQ_INT(1, g_iq_stops); LS_EQ_INT(1, g_begins);
    LS_EQ_STR("LR SWEEP", ls_wf_source_name());
}

LS_CASE(a_scan_that_fails_gives_the_radio_back_and_tries_again)
{
    fresh(); g_lr = g_wide_chip = true;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_lr_chip(true);
    ls_wf_source_view(915000000);
    ls_wf_source_pump();
    LS_EQ_UINT(915000000, scan_mid());
    LS_EQ_STR("LR LIVE", ls_wf_source_name());
    ls_wf_source_release();
    LS_CHECK(!g_scanning && !g_hold_asked);
    g_scan_result = ESP_FAIL;
    ls_wf_source_view(915000000);
    for (int i = 0; i < 5; ++i) ls_wf_source_pump();
    LS_EQ_INT(LS_WF_IDLE_FAILED, ls_wf_source_idle());
    LS_CHECK(!g_hold_asked && !g_scanning);
    LS_EQ_INT(0, g_iq_starts);
    LS_CHECK(ls_wf_source_lr_chip_get());
    g_scan_result = ESP_OK;
    ls_shim_time_set(esp_timer_get_time() + 2100000);
    ls_wf_source_pump();
    LS_EQ_UINT(915000000, scan_mid());
    ls_wf_source_release();
}

LS_CASE(parked_radio_keeps_its_bands_but_a_missing_chip_stays_blocked)
{
    fresh();
    g_parked = g_lr = true;
    g_caps = 0;
    LS_CHECK(!ls_wf_source_start(LS_WF_SRC_LORA));
    g_caps = LS_LORA_CAP_LORA | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5;
    LS_CHECK(ls_wf_source_start(LS_WF_SRC_LORA));
    LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_LORA, 8));
    LS_EQ_INT(0, g_begins);
    ls_wf_source_pump();
    LS_EQ_INT(1, g_begins);
    LS_EQ_UINT(1570000000u, g_scan_lo);
    LS_CHECK(g_hold_asked);
}

LS_CASE(lr_chip_marker_retunes_the_owned_view_on_the_next_pump)
{
    fresh(); g_lr = g_wide_chip = true;
    g_caps = LS_LORA_CAP_RX_EXT | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_lr_chip(true);
    ls_wf_source_view(1200000000);
    g_marker = 1200025000;
    ls_wf_source_pump();
    LS_EQ_STR("LR LIVE", ls_wf_source_name());
    LS_EQ_UINT(1200000000, g_feed.center_hz);
    LS_CHECK(test_tuner && test_tuner(LS_WF_OWNER_LORA, g_marker));
    LS_EQ_UINT(1200000000, scan_mid());
    ls_wf_source_pump();
    LS_EQ_UINT(g_marker, g_feed.center_hz);
    LS_EQ_INT(0, g_iq_starts);

    LS_CHECK(!test_tuner(LS_WF_OWNER_LORA, LS_LORA_RX_EXT_MIN_HZ - 1));
    LS_CHECK(!test_tuner(LS_WF_OWNER_LORA, LS_LORA_RX_EXT_MAX_HZ + 1));
    ls_wf_source_pump();
    LS_EQ_UINT(g_marker, scan_mid());
    LS_CHECK(test_tuner(LS_WF_OWNER_LORA, LS_LORA_RX_EXT_MIN_HZ));
    ls_wf_source_pump();
    LS_EQ_UINT(LS_LORA_RX_EXT_MIN_HZ, g_feed.center_hz - g_feed.span_hz / 2);     /* kept whole inside the input */
    LS_CHECK(test_tuner(LS_WF_OWNER_LORA, LS_LORA_RX_EXT_MAX_HZ));
    ls_wf_source_pump();
    LS_EQ_UINT(LS_LORA_RX_EXT_MAX_HZ, g_feed.center_hz + g_feed.span_hz / 2);

    ls_wf_source_lora_band(433000000, 434000000);
    ls_wf_source_pump();
    LS_EQ_UINT(433500000, scan_mid());
    LS_EQ_STR("LR SWEEP", ls_wf_source_name());
    ls_wf_source_release();
}

LS_CASE(lr_chip_tune_yields_to_a_decoder_before_the_next_pump)
{
    fresh(); g_lr = g_wide_chip = true;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_lr_chip(true);
    ls_wf_source_view(433920000);
    ls_wf_source_pump();
    LS_CHECK(test_tuner && test_tuner(LS_WF_OWNER_LORA, 433945000));
    P25.lr_iq_active = true;
    LS_CHECK(!test_tuner(LS_WF_OWNER_LORA, 433950000));
    lr_spec_begin(929000000);
    ls_wf_source_pump();
    LS_EQ_UINT(0, scan_mid());
    LS_EQ_INT(0, g_iq_starts);
    LS_CHECK(!test_tuner(LS_WF_OWNER_LORA, 929025000));
    ls_wf_source_release();
    LS_EQ_INT(0, g_iq_stops);
    LS_EQ_UINT(929000000, lr_spec_center());
}
/* A live I/Q capture holds the LR2021's SPI lock for its whole run: a band
   sweep started then would block the UI task on it. It waits instead. */
LS_CASE(lr_band_sweep_waits_while_a_live_iq_capture_holds_the_chip)
{
    fresh(); g_lr = true; g_stream_active = true;
    ls_wf_source_lora_band(433000000, 434000000); ls_wf_source_pump();
    LS_EQ_INT(0, g_begins); LS_CHECK(!g_hold_asked);
    LS_EQ_INT(LS_WF_IDLE_BUSY, ls_wf_source_idle());
    g_stream_active = false; ls_wf_source_pump();
    LS_EQ_INT(1, g_begins);
}
LS_CASE(lr_session_tap_never_starts_or_stops_decoder_capture)
{
    fresh(); g_lr = true; lr_spec_begin(929000000);
    ls_wf_source_pump(); LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
    uint8_t iq[1280] = {0};
    for (int k = 0; k < 80; ++k)
        lr_spec_feed(iq, sizeof(iq), (uint64_t)k*320, 1, 5000 + k*3, true);
    ls_shim_time_set(5240000); ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes); LS_EQ_UINT(125000, g_feed.span_hz);
    LS_EQ_UINT(929000000, g_feed.center_hz); LS_EQ_STR("LR IQ", ls_wf_source_name());
    LS_CHECK(test_tuner && !test_tuner(LS_WF_OWNER_LORA, 929025000));
    ls_wf_source_pump(); LS_EQ_INT(1, g_pushes);
    ls_wf_source_release(); LS_EQ_INT(0, g_iq_stops); LS_EQ_UINT(929000000, lr_spec_center());
}
LS_CASE(rtl_presence_and_out_of_range_do_not_start_lr_iq)
{
    fresh(); g_lr = g_rtl = true;
    ls_wf_source_pump(); LS_EQ_INT(0, g_iq_starts); LS_EQ_INT(0, g_begins);
    g_rtl = false; FM.freq_hz = 98000000;
    ls_wf_source_select(LS_WF_SRC_FM); ls_wf_source_pump();
    LS_EQ_INT(0, g_iq_starts); LS_EQ_INT(LS_WF_IDLE_STARTING, ls_wf_source_idle());
}

LS_CASE(the_sx1262s_sign_iq_draws_the_125_khz_view_under_its_own_name)
{
    fresh(); g_sx = true; ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_view(154785000); ls_wf_source_pump();
    LS_EQ_UINT(154785000, g_iq_hz); LS_EQ_INT(1, g_iq_starts); LS_EQ_INT(0, g_begins);
    LS_EQ_STR("SX IQ 125k", ls_wf_preset_current(LS_WF_SRC_LORA));
    uint8_t iq[1280] = {0};
    for (int k = 0; k < 80; ++k) lr_spec_feed(iq, sizeof(iq), (uint64_t)k*320, 1, 5000 + k*3, true);
    ls_shim_time_set(5240000); ls_wf_source_pump();
    LS_EQ_UINT(125000, g_feed.span_hz); LS_EQ_STR("SX IQ", ls_wf_source_name());
    /* The colours begin just under the noise, as in a sweep. */
    LS_CHECK(g_feed.scaled && g_feed.over_floor); LS_EQ_UINT(31, g_feed.dark);
    ls_wf_source_release(); g_sx = false;
}

LS_CASE(lr_iq_view_accepts_tuning_limits_and_p25_frequency)
{
    fresh(); g_lr = true;
    const uint32_t frequencies[] = {150000000, 960000000};
    for (int i = 0; i < 2; ++i) {
        ls_wf_source_view(frequencies[i]); ls_wf_source_pump();
        LS_EQ_UINT(frequencies[i], g_iq_hz);
        LS_EQ_STR("LR IQ 125k", ls_wf_preset_current(LS_WF_SRC_LORA));
        ls_wf_source_release();
    }
    s_tune_freq_hz = 851000000;
    ls_wf_source_select(LS_WF_SRC_P25); ls_wf_source_pump();
    LS_EQ_UINT(0, g_iq_hz); /* Opening a decoder cannot own another capture. */
    ls_wf_source_release();
}

LS_CASE(p25_iq_recovery_gap_does_not_start_a_competing_session)
{
    fresh(); g_lr = true; P25.lr_iq_active = true;
    g_p25_radio = LS_RSEL_LORA;
    ls_wf_source_select(LS_WF_SRC_P25); ls_wf_source_pump();
    LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
    LS_EQ_INT(LS_WF_IDLE_WAITING, ls_wf_source_idle());
}

LS_CASE(lr_fm_live_with_rtl_present_only_taps_the_fm_session)
{
    fresh(); g_lr = g_rtl = true; g_fm_streaming = true;
    FM.mode = FM_MODE_LISTEN; FM.freq_hz = 162550000; FM.lr_iq_active = true;
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump(); LS_EQ_INT(0, g_iq_starts);
    lr_spec_enable(true); lr_spec_begin(FM.freq_hz);
    uint8_t iq[1280] = {0};
    for (int k=0;k<100;k++) {
        ls_shim_time_advance(3000);
        lr_spec_feed(iq, sizeof(iq), (uint64_t)k*320, 1,
                     (uint32_t)(esp_timer_get_time()/1000), true);
        ls_wf_source_pump();
    }
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    LS_EQ_UINT(FM.freq_hz, g_feed.center_hz);
    LS_EQ_STR("LR IQ", ls_wf_source_name());
    LS_EQ_INT(0, g_iq_starts);
    ls_wf_source_release(); LS_EQ_INT(0, g_iq_stops);
    LS_EQ_UINT(FM.freq_hz, lr_spec_center());
}
LS_CASE(noaa_presets_select_all_seven_nfm_channels)
{
    fresh();
    int found = 0;
    for (int i=0;i<ls_wf_preset_count(LS_WF_SRC_FM);i++) {
        if (strncmp(ls_wf_preset_label(LS_WF_SRC_FM,i), "NOAA ",5)) continue;
        FM.mode = FM_MODE_WFM;
        LS_CHECK(ls_wf_preset_apply(LS_WF_SRC_FM,i));
        ls_wf_source_pump();
        LS_EQ_INT(FM_MODE_LISTEN,FM.mode);
        LS_EQ_UINT(162400000u+25000u*found,FM.freq_hz);
        found++;
    }
    LS_EQ_INT(7,found);
}
static bool lr_tap_enabled(void)
{
    bool on; uint32_t center, lines, gaps, skipped;
    lr_spec_stats(&on, &center, &lines, &gaps, &skipped);
    return on;
}
static void publish_lr_row(void)
{
    uint8_t iq[1280] = {0};
    for (int k = 0; k < 80; ++k)
        lr_spec_feed(iq, sizeof(iq), (uint64_t)k * 320, 1, 5000 + k * 3, true);
    ls_shim_time_set(5240000);
}
LS_CASE(p25_lr_iq_explicit_and_auto_enable_and_keep_the_tap)
{
    const ls_wf_src_t sources[] = {LS_WF_SRC_P25, LS_WF_SRC_AUTO};
    for (int i = 0; i < 2; ++i) {
        fresh(); g_lr = g_rtl = true; g_p25_radio = LS_RSEL_LORA;
        g_p25_streaming = P25.lr_iq_active = true;
        lr_spec_begin(155000000);
        ls_wf_source_select(sources[i]);
        LS_EQ_INT(LS_WF_SRC_P25, ls_wf_source_get());
        ls_wf_source_pump(); LS_CHECK(lr_tap_enabled()); LS_CHECK(!g_p25_feed);
        publish_lr_row(); ls_wf_source_pump();
        LS_EQ_INT(1, g_pushes); LS_CHECK(g_feed.iq);
        LS_EQ_UINT(155000000, g_feed.center_hz); LS_EQ_UINT(125000, g_feed.span_hz);
        ls_wf_source_pump(); LS_EQ_INT(1, g_pushes);
        LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
        ls_wf_source_release(); LS_CHECK(!lr_tap_enabled());
        LS_EQ_INT(0, g_iq_stops); LS_EQ_UINT(155000000, lr_spec_center());
        LS_CHECK(g_p25_streaming); LS_CHECK(P25.lr_iq_active);
    }
}
LS_CASE(fm_lr_active_keeps_its_source_and_session_with_or_without_rtl)
{
    const ls_wf_src_t sources[] = {LS_WF_SRC_FM, LS_WF_SRC_AUTO};
    for (int rtl = 0; rtl < 2; ++rtl) {
        for (int streaming = 0; streaming < 2; ++streaming) {
            for (int i = 0; i < 2; ++i) {
                fresh(); g_lr = true; g_rtl = rtl; g_fm_streaming = streaming;
                FM.mode = FM_MODE_LISTEN; FM.freq_hz = 162550000;
                FM.lr_iq_active = true;
                ls_wf_source_select(sources[i]);
                LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
                ls_wf_source_pump(); LS_CHECK(lr_tap_enabled());
                LS_EQ_INT(LS_WF_IDLE_WAITING, ls_wf_source_idle());
                lr_spec_begin(FM.freq_hz); publish_lr_row(); ls_wf_source_pump();
                LS_EQ_INT(1, g_pushes); LS_CHECK(g_feed.iq);
                LS_EQ_UINT(FM.freq_hz, g_feed.center_hz);
                LS_EQ_STR("LR IQ", ls_wf_source_name());
                ls_wf_source_pump(); LS_EQ_INT(1, g_pushes);
                LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
                ls_wf_source_release(); LS_CHECK(!lr_tap_enabled());
                LS_EQ_INT(0, g_iq_stops); LS_CHECK(FM.lr_iq_active);
                LS_EQ_UINT(FM.freq_hz, lr_spec_center());
            }
        }
    }
}
LS_CASE(p25_lr_acquiring_waits_without_starting_competing_capture)
{
    fresh(); g_lr = true; g_p25_radio = LS_RSEL_LORA; g_p25_streaming = true;
    ls_wf_source_pump();
    LS_EQ_INT(LS_WF_SRC_P25, ls_wf_source_get());
    LS_EQ_STR("LR IQ acquiring", ls_wf_source_idle_reason());
    LS_CHECK(!lr_tap_enabled()); LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
}
LS_CASE(fm_lr_uses_selected_receiver_tap_even_in_scan_mode)
{
    fresh(); g_lr = g_rtl = true; g_fm_radio = LS_RSEL_LORA;
    g_fm_streaming = true; FM.mode = FM_MODE_SCAN;
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump(); LS_CHECK(lr_tap_enabled());
    LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
    lr_spec_begin(152600000); publish_lr_row(); ls_wf_source_pump();
    LS_EQ_INT(1, g_pushes); LS_CHECK(g_feed.iq); LS_CHECK(!g_fm_spectrum_enabled);
    ls_wf_source_pump(); LS_EQ_INT(1, g_pushes);
    ls_wf_source_release(); LS_CHECK(!lr_tap_enabled()); LS_EQ_INT(0, g_iq_stops);
    LS_EQ_UINT(152600000, lr_spec_center()); LS_CHECK(g_fm_streaming);
}
LS_CASE(auto_on_an_sx_board_without_an_sdr_is_the_lora_view)
{
    fresh(); g_sx = true;
    LS_EQ_INT(LS_WF_SRC_LORA, ls_wf_source_get());
    g_rtl = true;
    LS_EQ_INT(LS_WF_SRC_AUTO, ls_wf_source_get());
    g_sx = g_rtl = false;
    LS_EQ_INT(LS_WF_SRC_AUTO, ls_wf_source_get());
}

LS_CASE(auto_lr_only_idle_starts_view_session_and_releases_it_once)
{
    fresh(); g_lr = true; ls_wf_source_view(155000000);
    LS_EQ_INT(LS_WF_SRC_LORA, ls_wf_source_get()); ls_wf_source_pump();
    LS_CHECK(lr_tap_enabled()); LS_EQ_UINT(155000000, g_iq_hz);
    LS_EQ_INT(1, g_iq_starts); LS_CHECK(g_hold_asked);
    LS_CHECK(!ls_wf_source_yield_lr_sweep());
    LS_EQ_INT(0, g_iq_stops); LS_CHECK(g_hold_asked);
    ls_wf_source_release(); LS_CHECK(!lr_tap_enabled()); LS_CHECK(!g_hold_asked);
    LS_EQ_INT(1, g_iq_stops); ls_wf_source_release(); LS_EQ_INT(1, g_iq_stops);
}
LS_CASE(rtl_app_receivers_ignore_an_unrelated_lr_capture)
{
    fresh(); g_lr = g_rtl = true; lr_spec_begin(155000000);
    g_p25_streaming = g_p25_ready = true;
    g_p25_snap = (p25_spectrum_snapshot_t){.center_hz = 851000000, .span_hz = 240000, .sequence = 1};
    ls_wf_source_pump();
    LS_EQ_INT(LS_WF_SRC_P25, ls_wf_source_get()); LS_EQ_INT(1, g_pushes);
    LS_CHECK(!lr_tap_enabled()); LS_EQ_UINT(851000000, g_feed.center_hz);
    g_p25_streaming = false; g_fm_streaming = g_fm_spectrum_ready = true;
    FM.mode = FM_MODE_WFM; ls_wf_source_pump();
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get()); LS_EQ_INT(2, g_pushes);
    LS_CHECK(!lr_tap_enabled()); LS_EQ_UINT(100000000, g_feed.center_hz);
    g_fm_spectrum_ready = false;
}

#include "switch_budget.h"
LS_CASE(decoder_switches_have_no_allocations_or_radio_commands)
{
    for (int app = 0; app < 2; ++app) for (int live = 0; live < 2; ++live) {
        fresh(); g_lr = true; g_rtl = false;
        g_p25_radio = g_fm_radio = LS_RSEL_LORA;
        P25.lr_iq_active = app == 0 && live;
        FM.lr_iq_active = app == 1 && live;
        g_p25_streaming = P25.lr_iq_active;
        g_fm_streaming = FM.lr_iq_active;
        unsigned calls = g_radio_calls;
        switch_budget_begin();
        for (int visit = 0; visit < 4; ++visit) {
            ls_wf_source_select(app ? LS_WF_SRC_FM : LS_WF_SRC_P25);
            ls_wf_source_pump();
            ls_wf_source_release();
        }
        LS_EQ_UINT(switch_budget_end(), 0);
        LS_EQ_UINT(g_radio_calls, calls);
    }
}

/* The FM session's IQ stream stops and starts again on the same channel (the
   status line reads IQ 0 B/s, gaps +1). The waterfall is a record of what
   was measured; the restart must not hand the picture to another owner or
   start a capture of its own on the chip FM is about to reclaim. */
LS_CASE(an_fm_iq_restart_in_auto_keeps_the_waterfall_and_leaves_the_chip_alone)
{
    const ls_wf_src_t sources[] = {LS_WF_SRC_AUTO, LS_WF_SRC_FM};
    for (int rtl = 0; rtl < 2; ++rtl) for (int i = 0; i < 2; ++i) {
        fresh(); g_lr = true; g_rtl = rtl; g_fm_radio = LS_RSEL_LORA;
        g_fm_streaming = true; FM.mode = FM_MODE_LISTEN; FM.freq_hz = 152600000;
        FM.lr_iq_active = true;
        ls_wf_source_select(sources[i]);
        lr_spec_begin(FM.freq_hz);
        ls_wf_source_pump(); publish_lr_row(); ls_wf_source_pump();
        LS_EQ_INT(1, g_pushes);
        LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
        const int owner_changes = g_owner_changes;
        const ls_wf_owner_t held = g_owner;

        /* Down: the session ends, the receiver reads as stopped. */
        FM.lr_iq_active = false; g_fm_streaming = false; lr_spec_end();
        for (int t = 0; t < 5; ++t) { ls_shim_time_advance(100000); ls_wf_source_pump(); }
        LS_EQ_INT(owner_changes, g_owner_changes);
        LS_EQ_INT(0, g_iq_starts); LS_CHECK(!g_hold_asked);
        LS_EQ_INT(0, g_iq_stops);

        /* Up again, same channel: the next row lands on the same picture. */
        FM.lr_iq_active = true; g_fm_streaming = true; lr_spec_begin(FM.freq_hz);
        ls_wf_source_pump();    /* the tap is switched back on by the next UI tick */
        publish_lr_row(); ls_wf_source_pump();
        LS_EQ_INT(2, g_pushes);
        LS_EQ_INT(owner_changes, g_owner_changes);
        LS_CHECK(g_owner == held);
        LS_EQ_INT(0, g_iq_starts);
    }
}

/* A receiver that has really gone away still gives the source back, once the
   grace is over: the hold is for a restart, not for ever. */
LS_CASE(an_fm_stream_that_stays_down_lets_auto_move_on)
{
    fresh(); g_lr = true; g_rtl = false; g_fm_radio = LS_RSEL_LORA;
    g_fm_streaming = true; FM.mode = FM_MODE_LISTEN; FM.freq_hz = 152600000;
    FM.lr_iq_active = true; lr_spec_begin(FM.freq_hz);
    ls_wf_source_pump(); publish_lr_row(); ls_wf_source_pump();
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    FM.lr_iq_active = false; g_fm_streaming = false; lr_spec_end();
    ls_wf_source_pump();
    LS_EQ_INT(LS_WF_SRC_FM, ls_wf_source_get());
    ls_shim_time_advance(5000000);
    LS_EQ_INT(LS_WF_SRC_LORA, ls_wf_source_get());
}

LS_CASE(lr_fm_marker_reports_range_and_relocks_manual_tune)
{
    fresh(); g_lr=true; g_fm_radio=LS_RSEL_LORA; g_fm_streaming=true;
    FM.mode=FM_MODE_LISTEN; FM.freq_hz=152600000; FM.lr_iq_active=true;
    lr_spec_begin(FM.freq_hz);
    ls_wf_source_select(LS_WF_SRC_FM); ls_wf_source_pump();
    lakeshark_fm_frequency_lock(true);
    LS_CHECK(!test_tuner(LS_WF_OWNER_LORA,81000000));
    LS_EQ_STR(tune_reason,"below LR2021 range (85 MHz)");
    LS_CHECK(test_tuner(LS_WF_OWNER_LORA,433920000));
    LS_EQ_UINT(lakeshark_fm_frequency_lock_hz(),433920000);
}

/* `wf` on a board whose waterfall has not run this boot: no pump has set an
   idle reason, so it is NULL. The console printed it with %s and the P4's
   newlib strlen()ed the NULL - a Load access fault right after the WFSRC
   stops line. The status reads "-" instead. */
LS_CASE(wf_status_without_an_idle_reason_reads_a_dash)
{
    char line[256];
    size_t n = ls_wf_source_format_status(line, sizeof(line), 2, 31, 5, 1, 1, NULL);
    LS_EQ_UINT(strlen(line), n);
    LS_EQ_STR(line, "WFSRC stops=2 last_sweep_row_ms=31\n"
                    "WFSRC pumps=5 mesh_asks=1 granted=1 reason=\"-\"\n");
    ls_wf_source_format_status(line, sizeof(line), 0, 0, 0, 0, 0, "Waiting for LR chip");
    LS_CHECK(strstr(line, "reason=\"Waiting for LR chip\"\n") != NULL);
    /* The live one never hands the console a NULL either. */
    ls_wf_source_status(line, sizeof(line));
    LS_CHECK(strstr(line, "(null)") == NULL);
    LS_CHECK(strstr(line, "reason=\"") != NULL);
}

/* ---- what a radio is asked to show -------------------------------------- */

static uint64_t g_saved[10];
static int g_saves;
uint64_t settings_get_wf_view(int slot) { return g_saved[slot]; }
void settings_set_wf_view(int slot, uint64_t v) { g_saved[slot] = v; g_saves++; }

LS_CASE(an_lr2021_is_parked_or_swept_where_it_is_told_and_remembers_both)
{
    fresh(); g_lr = true;
    g_caps = LS_LORA_CAP_RX_EXT | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_lr_chip(true);
    const char *why = "?";
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 868000000u - 62500u, 868000000u + 62500u, &why));
    LS_CHECK(why == NULL);
    ls_wf_source_pump();
    LS_EQ_UINT(868000000u, g_iq_hz);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 868000000u, 869500000u, &why));
    ls_wf_source_pump();
    LS_EQ_UINT(868000000u, g_scan_lo); LS_EQ_UINT(869500000u, g_scan_hi);
    uint32_t pts = 0, per = 0;
    LS_CHECK(ls_wf_source_detail(&pts, &per));
    LS_CHECK(pts >= 64 && per && (uint64_t)pts * per <= 1500000u);

    ls_wf_view_t v; uint32_t lo, hi;
    ls_wf_source_get_view(LS_WF_SRC_LORA, &v, &lo, &hi);
    LS_EQ_INT(LS_WF_VIEW_SWEEP, v); LS_EQ_UINT(868000000u, lo); LS_EQ_UINT(869500000u, hi);
    ls_wf_source_remembered(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, &lo, &hi);
    LS_EQ_UINT(868000000u, lo + (hi - lo) / 2);

    /* Leaving writes it once; coming back finds it. */
    g_saves = 0;
    ls_wf_source_release();
    LS_EQ_INT(2, g_saves);
    LS_CHECK(!ls_wf_source_detail(&pts, &per));
    ls_wf_source_release();
    LS_EQ_INT(2, g_saves);
    ls_wf_source_pump();
    LS_EQ_UINT(868000000u, g_scan_lo);

    LS_CHECK(!ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 1400000000u, 1600000000u, &why));
    LS_CHECK(why && strlen(why) < 40);
    LS_CHECK(!ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 50000000u, 50250000u, &why));
    LS_CHECK(why && strlen(why) < 40);
    LS_CHECK(!ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 2600000000u, 2800000000u, &why));
    LS_CHECK(!ls_wf_source_set_view(LS_WF_SRC_P25, LS_WF_VIEW_SWEEP, 851000000u, 869000000u, &why));
    ls_wf_source_get_view(LS_WF_SRC_LORA, &v, &lo, &hi);
    LS_EQ_UINT(868000000u, lo);
    uint32_t r[4][2];
    LS_EQ_INT(2, ls_wf_source_limits(LS_WF_SRC_LORA, r, 4));
    LS_EQ_UINT(85000000u, r[0][0]); LS_EQ_UINT(2740000000u, r[1][1]);
    ls_wf_source_release();
}

LS_CASE(an_lr2021_parks_two_megahertz_wide_and_zoom_asks_it_for_less)
{
    fresh(); g_lr = g_wide_chip = true;
    ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_lr_chip(true);
    uint32_t s[12];
    LS_EQ_INT(6, ls_wf_source_live_spans(LS_WF_SRC_LORA, s, 12));
    LS_EQ_UINT(5000000u, s[0]); LS_EQ_UINT(125000u, s[5]);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 432920000u, 434920000u, NULL));
    ls_wf_source_pump();
    LS_EQ_UINT(432920000u, g_scan_lo); LS_EQ_UINT(434920000u, g_scan_hi);
    LS_EQ_INT(500, g_row_n);
    LS_CHECK(!test_zoomer(LS_WF_OWNER_LORA, 64, 433500000));          /* nothing finer there: the picture crops */
    LS_CHECK(test_zoomer(LS_WF_OWNER_LORA, 4, 433500000));
    ls_wf_source_pump(); ls_wf_source_pump();
    LS_EQ_UINT(433250000u, g_scan_lo); LS_EQ_UINT(433750000u, g_scan_hi);
    LS_EQ_INT(500, g_row_n); LS_EQ_UINT(500000u, g_feed.span_hz);
    LS_EQ_INT(1, g_begins);                                           /* moved, not begun again */
    LS_CHECK(test_zoomer(LS_WF_OWNER_LORA, 1, 0));
    /* The mark's TUNE in a sweep parks there. */
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_SWEEP, 902000000u, 928000000u, NULL));
    ls_wf_source_pump();
    LS_CHECK(test_tuner(LS_WF_OWNER_LORA, 906875000u));
    ls_wf_view_t v; uint32_t lo, hi;
    ls_wf_source_get_view(LS_WF_SRC_LORA, &v, &lo, &hi);
    LS_EQ_INT(LS_WF_VIEW_LIVE, v); LS_EQ_UINT(906875000u, lo + (hi - lo) / 2);
    ls_wf_source_release();
}

LS_CASE(fm_sweeps_typed_ends_and_goes_back_to_its_channel)
{
    fresh(); g_fm_streaming = true; FM.freq_hz = 155000000u;
    FM.scan_bins = 128;
    ls_wf_source_select(LS_WF_SRC_FM);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_SWEEP, 445000000u, 447500000u, NULL));
    LS_EQ_INT(FM_MODE_SCAN, FM.mode);
    LS_EQ_UINT(445000000u, FM.scan_start_hz); LS_EQ_UINT(447500000u, FM.scan_stop_hz);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_LIVE, 446000000u - 32000u, 446000000u + 32000u, NULL));
    LS_CHECK(FM.mode != FM_MODE_SCAN);
    LS_EQ_UINT(446000000u, FM.freq_hz);
    ls_wf_view_t v; uint32_t lo, hi;
    ls_wf_source_get_view(LS_WF_SRC_FM, &v, &lo, &hi);
    LS_EQ_INT(LS_WF_VIEW_LIVE, v); LS_EQ_UINT(64000u, hi - lo);
    uint32_t s[12];
    LS_CHECK(ls_wf_source_live_spans(LS_WF_SRC_FM, s, 12) >= 4 && s[0] == 256000u);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_FM, LS_WF_VIEW_LIVE, 446000000u - 128000u, 446000000u + 128000u, NULL));
    ls_wf_source_release();
}

static bool g_c6_up, g_c6_no; static uint32_t g_c6_lo;
static bool c6_start(ls_wf_view_t v, uint32_t lo, uint32_t hi, const char **why)
{ (void)v; (void)hi; if (g_c6_no) { *why = "Wi-Fi is on"; return false; } g_c6_lo = lo; g_c6_up = true; return true; }
static bool c6_pump(void) { return g_c6_up; }
static void c6_stop(void) { g_c6_up = false; }
LS_CASE(the_c6_is_blocked_until_its_view_is_loaded)
{
    static const ls_wf_c6_ops_t ops = { .start = c6_start, .pump = c6_pump, .stop = c6_stop };
    const char *why = NULL;
    fresh();
    LS_EQ_STR("C6 view not loaded", ls_wf_source_blocked(LS_WF_SRC_C6));
    LS_CHECK(!ls_wf_source_start(LS_WF_SRC_C6));
    LS_CHECK(!ls_wf_source_set_view(LS_WF_SRC_C6, LS_WF_VIEW_SWEEP, 2400000000u, 2480000000u, &why) && why);
    ls_wf_source_c6_register(&ops);
    LS_CHECK(ls_wf_source_start(LS_WF_SRC_C6));
    g_c6_no = true; ls_wf_source_pump();
    LS_EQ_STR("Wi-Fi is on", ls_wf_source_idle_reason());
    g_c6_no = false;
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_C6, LS_WF_VIEW_SWEEP, 2400000000u, 2480000000u, &why));
    ls_wf_source_pump();
    LS_EQ_STR("C6", ls_wf_source_name());
    ls_wf_source_release(); LS_CHECK(!g_c6_up);
    ls_wf_source_pump(); LS_CHECK(g_c6_up); LS_EQ_UINT(2400000000u, g_c6_lo);
    ls_wf_source_c6_register(NULL); LS_CHECK(!g_c6_up);
    ls_wf_source_release();
}

/* A width the LR2021 left behind reads as the one the SX1262 draws. */
LS_CASE(a_live_width_the_sx1262_does_not_have_reads_as_the_one_it_draws)
{
    const char *why; uint32_t lo, hi; ls_wf_view_t v;
    fresh(); g_lr = true; ls_wf_source_select(LS_WF_SRC_LORA);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 910400000u, 910650000u, &why));
    g_lr = false; g_sx = true;
    ls_wf_source_remembered(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, &lo, &hi);
    LS_EQ_UINT(125000, hi - lo); LS_EQ_UINT(910525000u, lo + (hi - lo) / 2);
    ls_wf_source_get_view(LS_WF_SRC_LORA, &v, &lo, &hi);
    LS_EQ_UINT(125000, hi - lo);
    ls_wf_source_release(); g_sx = false;
}

bool ls_wf_source_pan(ls_wf_owner_t, uint32_t, int, bool);
/* The draw pans to the dial of the last row on every frame. */
LS_CASE(a_typed_frequency_outlives_the_pan_of_the_old_picture)
{
    const char *why; uint32_t lo, hi;
    fresh(); g_sx = true; ls_wf_source_select(LS_WF_SRC_LORA);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 926949500u, 927074500u, &why));
    ls_wf_source_pump(); LS_EQ_UINT(927012000u, g_iq_hz);
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 433857500u, 433982500u, &why));
    LS_CHECK(ls_wf_source_pan(LS_WF_OWNER_LORA, 927012000u, 0, false));
    ls_wf_source_pump(); LS_EQ_UINT(433920000u, g_iq_hz);
    /* A drag moves it, letting go at the dial moves it back. */
    LS_CHECK(ls_wf_source_pan(LS_WF_OWNER_LORA, 433920000u, 50000, false));
    ls_wf_source_pump(); LS_EQ_UINT(433970000u, g_iq_hz);
    LS_CHECK(ls_wf_source_pan(LS_WF_OWNER_LORA, 433920000u, 0, false));
    ls_wf_source_pump(); LS_EQ_UINT(433920000u, g_iq_hz);
    /* Dragged, then typed. */
    LS_CHECK(ls_wf_source_pan(LS_WF_OWNER_LORA, 433920000u, 50000, false));
    LS_CHECK(ls_wf_source_set_view(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, 868000000u, 868125000u, &why));
    LS_CHECK(ls_wf_source_pan(LS_WF_OWNER_LORA, 433970000u, 0, false));
    ls_wf_source_remembered(LS_WF_SRC_LORA, LS_WF_VIEW_LIVE, &lo, &hi);
    LS_EQ_UINT(868062500u, lo + (hi - lo) / 2);
    ls_wf_source_release(); g_sx = false;
}

/* The SX1262 has no LoRa settings while it streams I/Q. Last in the file so
   that it runs first: a band picked by another case stays picked. */
LS_CASE(the_channel_view_stays_on_its_channel_once_the_sx1262_streams)
{
    fresh_unbanded(); g_sx = true; ls_wf_source_select(LS_WF_SRC_LORA);
    ls_wf_source_pump();
    LS_EQ_UINT(433920000, g_iq_hz); LS_EQ_INT(1, g_iq_starts);
    g_cfg_gone = true;
    for (int i = 0; i < 4; ++i) ls_wf_source_pump();
    LS_EQ_INT(0, g_iq_stops); LS_EQ_INT(0, g_begins); LS_EQ_UINT(433920000, g_iq_hz);
    ls_wf_source_release(); g_sx = g_cfg_gone = false;
}
