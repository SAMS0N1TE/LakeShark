/* The one waterfall. See ls_waterfall.h for why there is only one. */
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_waterfall.h"
#include "ls_scope.h"
#include "ls_rf_panel.h"
#include "ls_options.h"
#include "ls_i18n.h"
#include "ls_rffe_ui.h"
#include "ls_motion.h"
#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_attr.h"

#include "ls_tui_ui.h"
#include "ls_key_face.h"
#include "ls_key_ink.h"
#include "ls_slide.h"
#include "ls_deskui.h"
/* ls_tui_daylight: which way round the ground is. */
#include "ls_theme.h"
#include "ls_pixel_wf.h"
#include "ls_cold.h"
#include "ls_textpack.h"

/* ------------------------------------------------------------------ state */

static bool s_pending_gap;
static EXT_RAM_BSS_ATTR bool s_row_gap[LS_WF_ROWS_MAX];
static EXT_RAM_BSS_ATTR uint8_t s_history[LS_WF_ROWS_MAX][LS_WF_BINS_MAX];
LS_PLAIN_STATIC(s_history);
static uint8_t (*s_hist)[LS_WF_BINS_MAX];
static int      s_head;                  /* newest row index                */
static int      s_filled;                /* rows written since the claim    */
static int      s_nbins;                 /* bins the source actually gives  */

static ls_wf_owner_t s_owner;
static ls_wf_tune_fn s_tuner;
static char s_tune_note[64];
static int64_t s_tune_note_until;
void ls_wf_set_tuner(ls_wf_tune_fn tuner) {s_tuner=tuner;}
static char          s_label[16];
LS_PLAIN_STATIC(s_label);

static ls_wf_feed_t  s_feed;
static bool          s_have_feed;
static EXT_RAM_BSS_ATTR uint8_t s_preview[LS_WF_BINS_MAX];
static bool s_have_preview;

/* Averaging is a RUNNING average, and it does not slow the scroll. */

static EXT_RAM_BSS_ATTR uint16_t s_acc[LS_WF_BINS_MAX];
static bool     s_acc_primed;
static uint8_t  s_decim_n;

static EXT_RAM_BSS_ATTR uint8_t  s_peak[LS_WF_BINS_MAX];

static ls_scope_t s_scope;
static uint32_t s_step, s_dial, s_center, s_width;
static int s_bottom, s_shift;
static tui_rect s_arrow;
static EXT_RAM_BSS_ATTR uint32_t s_origin[LS_WF_ROWS_MAX];
static uint32_t s_native_span;
extern bool ls_wf_source_pan(ls_wf_owner_t,uint32_t,int,bool) __attribute__((weak));
static bool s_interactive, s_requested;

void ls_wf_scope(uint32_t dial, uint32_t step, int bottom)
{
    s_requested = true;
    s_dial = dial;
    s_step = step;
    s_bottom = bottom;
}
bool ls_wf_window(uint32_t *left, uint32_t *width)
{
    *left = s_center > s_width / 2 ? s_center - s_width / 2 : 0;
    *width = s_width;
    return s_width != 0;
}
uint32_t ls_rf_dial(void) { return s_interactive && s_have_feed ? s_dial : 0; }
const char *ls_rf_note(void) { return s_have_feed && s_feed.live ? s_feed.note : NULL; }
uint32_t ls_wf_pending(void) { return s_interactive ? (s_scope.mark ? s_scope.mark : s_scope.offset && s_arrow.h ? s_dial : 0) : 0; }

static bool     s_marker_initial;
static int      s_marker = -1;           /* display column, -1 for none     */
static int      s_marker_on_mark = -1;   /* column of the dial, set by the feed */
static uint8_t  s_marker_on_mark_zoom;
/* Display-only crop. This survives source claims so the shared instrument
   presents one consistent zoom across FM, P25, and swept sources. */
static uint8_t  s_zoom = 1;
static ls_wf_zoom_fn s_zoomer;
static bool     s_real_zoom;             /* the source narrowed its span   */
static ls_wf_owner_t s_zoom_owner;
void ls_wf_set_zoomer(ls_wf_zoom_fn zoomer) { s_zoomer = zoomer; }
void ls_wf_scope_drop(void) { s_scope.mark = 0; s_scope.offset = 0; s_scope.dragging = false; }
void ls_wf_zoom_drop(void) { if (s_real_zoom) { s_real_zoom = false; s_zoom = 1; } }

static ls_wf_cfg_t s_cfg = {
    .split_pct = 25, .ref = 0, .range = 16, .palette = LS_WF_PAL_HEAT,

    .avg = 1, .decim = 1, .grain = LS_WF_GRAIN_SHADE, .paused = false,
};

/* One deferred settings write keeps the display preferences together. */
static bool s_cfg_loaded;
static uint32_t cfg_packed(void)
{
    return s_cfg.split_pct | ((uint32_t)(s_cfg.ref + 8) << 7)
        | ((uint32_t)s_cfg.range << 12) | ((uint32_t)s_cfg.palette << 17)
        | ((uint32_t)s_cfg.avg << 19) | ((uint32_t)s_cfg.decim << 23)
        | ((uint32_t)s_cfg.peak_hold << 27) | ((uint32_t)(s_cfg.grain & 3) << 28)
        | ((uint32_t)s_cfg.paused << 30) | ((uint32_t)(s_cfg.grain >> 2) << 31);
}
LS_COLD static void cfg_load(void)
{
    if (s_cfg_loaded) return;
    s_cfg_loaded = true;
    const uint32_t v = settings_get_waterfall(UINT32_MAX);
    if (v == UINT32_MAX) return;
    ls_wf_cfg_t cfg = {
        .split_pct = v & 127, .ref = (int)((v >> 7) & 31) - 8,
        .range = (v >> 12) & 31, .palette = (v >> 17) & 3,
        .avg = (v >> 19) & 15, .decim = (v >> 23) & 15,
        .peak_hold = (v >> 27) & 1, .grain = ((v >> 28) & 3) | ((v >> 31) << 2),
        .paused = false,        /* what was held is gone after a restart; the page would open black */
    };
    if (cfg.split_pct > 100 || cfg.split_pct % 25 || cfg.ref < -8 || cfg.ref > 8
        || cfg.range < 4 || cfg.range > 16
        || (cfg.avg != 1 && cfg.avg != 2 && cfg.avg != 4 && cfg.avg != 8)
        || (cfg.decim != 1 && cfg.decim != 2 && cfg.decim != 4 && cfg.decim != 8)
        || cfg.grain >= LS_WF_GRAIN__COUNT) return;
    s_cfg = cfg;
}
static void cfg_save(void) { settings_set_waterfall(cfg_packed()); }

static ls_wf_stats_t s_st;
static int64_t       s_last_push_us;
static uint32_t      s_row_ms_n;

/* Where the control bar landed, so a tap outside it can be handled as a tap
   on the plot instead of being swallowed. */
static tui_rect s_bar_rect, s_plot_rect;
/* Landscape only: the button strip is put away. Off by default, so
   the controls are there until somebody asks for the room. */
static bool s_bar_hidden;
static int      s_focus = -1;

/* ------------------------------------------------------------------ colour */

static const uint8_t PAL[LS_WF_PAL__COUNT][16] = {
    [LS_WF_PAL_HEAT] = {
        TUI_BLACK, TUI_BLUE, TUI_BLUE, TUI_BLUE | TUI_BRIGHT,
        TUI_BLUE | TUI_BRIGHT, TUI_CYAN, TUI_CYAN, TUI_CYAN | TUI_BRIGHT,
        TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_YELLOW,
        TUI_YELLOW | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT,
        TUI_RED | TUI_BRIGHT, TUI_RED | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT },
    [LS_WF_PAL_ICE] = {
        TUI_BLACK, TUI_BLUE, TUI_BLUE, TUI_BLUE,
        TUI_BLUE | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT, TUI_CYAN, TUI_CYAN,
        TUI_CYAN, TUI_CYAN | TUI_BRIGHT, TUI_CYAN | TUI_BRIGHT,
        TUI_CYAN | TUI_BRIGHT, TUI_WHITE, TUI_WHITE,
        TUI_WHITE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT },
    [LS_WF_PAL_PHOSPHOR] = {
        TUI_BLACK, TUI_GREEN, TUI_GREEN, TUI_GREEN, TUI_GREEN, TUI_GREEN,
        TUI_GREEN, TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT,
        TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT,
        TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT,
        TUI_WHITE, TUI_WHITE, TUI_WHITE | TUI_BRIGHT },
    [LS_WF_PAL_NEON] = {
        TUI_BLACK, TUI_MAGENTA, TUI_MAGENTA, TUI_MAGENTA,
        TUI_MAGENTA | TUI_BRIGHT, TUI_MAGENTA | TUI_BRIGHT,
        TUI_BLUE | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT, TUI_CYAN,
        TUI_CYAN | TUI_BRIGHT, TUI_CYAN | TUI_BRIGHT,
        TUI_GREEN | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT,
        TUI_YELLOW | TUI_BRIGHT, TUI_WHITE, TUI_WHITE | TUI_BRIGHT },
};

static const char *const PAL_NAME[LS_WF_PAL__COUNT] = {
    "HEAT", "ICE", "PHOS", "NEON"
};

/* Daylight uses neutral low-level ink and one color family per scale.
 * Increasing power always darkens the mark; ASCII density and bar height
 * carry detail without cycling weak signals through unrelated hues. */
static const uint8_t PAL_DAY[LS_WF_PAL__COUNT][16] = {
    [LS_WF_PAL_HEAT] = {
        TUI_BLACK, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT,
        TUI_BLACK | TUI_BRIGHT, TUI_BLUE, TUI_BLUE, TUI_BLUE,
        TUI_CYAN, TUI_CYAN, TUI_RED | TUI_BRIGHT, TUI_RED | TUI_BRIGHT,
        TUI_RED | TUI_BRIGHT, TUI_RED | TUI_BRIGHT, TUI_RED | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT },
    [LS_WF_PAL_ICE] = {
        TUI_BLACK, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT,
        TUI_BLACK | TUI_BRIGHT, TUI_BLUE, TUI_BLUE, TUI_BLUE,
        TUI_BLUE, TUI_BLUE, TUI_BLUE | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT,
        TUI_BLUE | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT },
    [LS_WF_PAL_PHOSPHOR] = {
        TUI_BLACK, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT,
        TUI_BLACK | TUI_BRIGHT, TUI_GREEN, TUI_GREEN, TUI_GREEN,
        TUI_GREEN, TUI_GREEN, TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT,
        TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT },
    [LS_WF_PAL_NEON] = {
        TUI_BLACK, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT, TUI_BLACK | TUI_BRIGHT,
        TUI_BLACK | TUI_BRIGHT, TUI_MAGENTA, TUI_MAGENTA, TUI_MAGENTA,
        TUI_MAGENTA, TUI_MAGENTA, TUI_MAGENTA | TUI_BRIGHT, TUI_MAGENTA | TUI_BRIGHT,
        TUI_MAGENTA | TUI_BRIGHT, TUI_MAGENTA | TUI_BRIGHT, TUI_MAGENTA | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT },
};

static bool s_light;

static inline uint8_t level_colour(int palette, int level, bool light)
{
    if (palette < 0 || palette >= LS_WF_PAL__COUNT) palette = 0;
    return (light ? PAL_DAY : PAL)[palette][level & 0x0F];
}

uint8_t ls_wf_level_colour(int palette, int level, bool light_ground)
{
    return level_colour(palette, level, light_ground);
}

/* What the sixteen levels are stretched between. */

static int s_auto_lo = 0, s_auto_hi = 255;
static int s_auto_top = 255;   /* the loudest recent bin, smoothed */
static int s_axis_lo = 0;      /* the trace's foot; a scaled feed's is under its noise */
static bool s_auto_seeded;     /* the first row sets these outright */

/* Each row keeps the automatic window it was written with. */

static EXT_RAM_BSS_ATTR uint8_t s_row_lo[LS_WF_ROWS_MAX], s_row_hi[LS_WF_ROWS_MAX];

static inline int level_between(uint8_t raw, int lo, int hi)
{
    if (hi - lo < 8) hi = lo + 8;                   /* never divide by ~0   */

    int v = ((int)raw - lo) * 15 / (hi - lo);

    v -= (int)s_cfg.ref;
    const int span = s_cfg.range ? s_cfg.range : 16;
    v = v * 16 / span;

    if (v < 0)  v = 0;
    if (v > 15) v = 15;
    return v;
}

static inline int level_of(uint8_t raw)
{
    return level_between(raw, s_auto_lo, s_auto_hi);
}

/* Another range, width or kind of row than the one before: nothing learned
   from that one is right for it. A retune inside the picture keeps the scale. */
static void scale_for(const ls_wf_feed_t *f, int n)
{
    if (!f || !s_have_feed) return;
    const uint32_t moved = f->center_hz > s_feed.center_hz ? f->center_hz - s_feed.center_hz : s_feed.center_hz - f->center_hz;
    if (f->span_hz != s_feed.span_hz || moved >= f->span_hz || f->iq != s_feed.iq || f->scaled != s_feed.scaled ||
        f->floor_db != s_feed.floor_db || f->top_db != s_feed.top_db || n != s_nbins) s_auto_seeded = false;
}

#ifndef ESP_PLATFORM
/* For the host: how high the middle of the newest row stands in the trace,
   percent, and its colour level. */
void ls_wf_noise_at(int *percent, int *level)
{
    int hist[256] = {0}, sum = 0, v = 0;
    const uint8_t *row = s_hist && s_filled ? s_hist[s_head] : NULL;
    *percent = *level = -1;
    if (!row || !s_nbins) return;
    for (int i = 0; i < s_nbins; i++) hist[row[i]]++;
    while (v < 255 && (sum += hist[v]) <= s_nbins / 2) v++;
    const int hi = s_auto_top > s_axis_lo + 16 ? s_auto_top : s_axis_lo + 16;
    *percent = (v - s_axis_lo) * 100 / (hi - s_axis_lo);
    *level = level_between((uint8_t)v, (uint8_t)s_auto_lo, (uint8_t)s_auto_hi);
}
#endif

/* A history row through its own window. A row past what has been
   written has none of its own, and takes the current one. */
static inline int level_in_row(uint8_t raw, int row_back)
{
    if (row_back < 0 || row_back >= s_filled) return level_of(raw);
    const int idx = (s_head - row_back + LS_WF_ROWS_MAX * 2) % LS_WF_ROWS_MAX;
    return level_between(raw, s_row_lo[idx], s_row_hi[idx]);
}

/* The row as the eye gets it: one pass over the bins through the same
   level_of the renderer uses, counted. Cheap - sixteen buckets over at most
   256 bins, once per accepted row, which is at most a few times a second. */
static void measure_levels(const uint8_t *row, int n)
{
    memset(s_st.level_hist, 0, sizeof(s_st.level_hist));
    s_st.at_floor = s_st.at_ceiling = 0;
    s_st.levels_used = 0;
    s_st.level_lo = 15;
    s_st.level_hi = 0;
    s_st.row_bins = (uint16_t)(n > 0 ? n : 0);
    if (n <= 0) { s_st.level_lo = 0; return; }

    for (int i = 0; i < n; i++) {
        int v = level_of(row[i]);
        if (v < 0) v = 0;
        if (v > 15) v = 15;
        s_st.level_hist[v]++;
        if (v == 0)  s_st.at_floor++;
        if (v == 15) s_st.at_ceiling++;
        if (v < s_st.level_lo) s_st.level_lo = (uint8_t)v;
        if (v > s_st.level_hi) s_st.level_hi = (uint8_t)v;
    }
    for (int v = 0; v < 16; v++)
        if (s_st.level_hist[v]) s_st.levels_used++;
}

/* How TALL a spectrum bar is, which is a different question. */

static inline int height_of(uint8_t raw)
{
    int lo = s_axis_lo, hi = s_auto_top;
    if (hi - lo < 16) hi = lo + 16;
    int v = ((int)raw - lo) * 15 / (hi - lo);
    if (v < 0)  v = 0;
    if (v > 15) v = 15;
    return v;
}

/* The window a row is drawn through, from a quarter-scale histogram.

   The middle of the noise is the dark end, so an empty band is an even
   ground and not a coloured haze, and full colour is 36 dB over it, whatever
   the strongest signal does: 6 dB look the same in every picture. A percentile
   and not the minimum for the noise, because one dead bin - a DC spike notched
   to zero - would peg the floor at nothing. The trace stands a little under the noise. */
static void track_scale(const uint8_t *row, int n)
{
    if (n <= 0) return;

    int hist[64] = { 0 };
    for (int i = 0; i < n; i++) hist[row[i] >> 2]++;

    int seen = 0, b25 = 0, b50 = 0, b75 = 0, top = 0;
    for (int b = 0; b < 64; b++) {
        seen += hist[b];
        if (seen <= n / 4) b25 = b;
        if (seen <= n / 2) b50 = b;
        if (seen <= n * 3 / 4) b75 = b;
        if (hist[b]) top = b * 4 + 3;
    }
    /* Inside the middle bucket by how much of it is under the median. */
    int under = 0;
    for (int b = 0; b < b50; b++) under += hist[b];
    const int mid = b50 * 4 + (hist[b50] ? (n / 2 - under) * 4 / hist[b50] : 0);

    /* The noise is the quietest of the last rows, not this one: a burst that
       fills the band lifts every bin, and a floor that went up with it left
       the quiet rows after it black. The top is the loudest of the same rows,
       so the scale stands still between bursts. Two blocks of eight rows. */
    static int low[2], foot[2], loud[2], wide[2];
    static uint8_t rows;
    const int foot_now = b25 * 4 - 6, wide_now = ((b75 - b25) * 4 + 3) * 6;
    if (!s_auto_seeded || ++rows >= 8) {
        rows = 0;
        low[1] = s_auto_seeded ? low[0] : mid; low[0] = mid;
        foot[1] = s_auto_seeded ? foot[0] : foot_now; foot[0] = foot_now;
        loud[1] = s_auto_seeded ? loud[0] : top; loud[0] = top;
        wide[1] = s_auto_seeded ? wide[0] : wide_now; wide[0] = wide_now;
    } else {
        if (mid < low[0]) low[0] = mid;
        if (foot_now < foot[0]) foot[0] = foot_now;
        if (top > loud[0]) loud[0] = top;
        if (wide_now > wide[0]) wide[0] = wide_now;
    }
    int axis = foot[0] < foot[1] ? foot[0] : foot[1];
    if (axis < 0) axis = 0;
    int lo = low[0] < low[1] ? low[0] : low[1];
    top = loud[0] > loud[1] ? loud[0] : loud[1];
    if (top < lo + 16) top = lo + 16;
    const float db = s_feed.top_db - s_feed.floor_db, step = 255.0f / (db > 1 ? db : 100);
    int hi = lo + (int)(36 * step);
    if (s_cfg.grain != LS_WF_GRAIN_PIXEL && s_cfg.grain != LS_WF_GRAIN_SMOOTH) {
        /* Characters show the noise as their lightest marks. */
        const int span = wide[0] > wide[1] ? wide[0] : wide[1];
        lo = axis;
        hi = lo + (span < 40 ? 40 : span > 180 ? 180 : span);
    }
    if (hi > 255) hi = 255;
    if (top < hi) top = hi;                       /* a quiet band is not blown up */

    if (!s_auto_seeded) {
        s_auto_seeded = true;
        s_auto_lo = lo; s_auto_hi = hi; s_auto_top = top; s_axis_lo = axis;
    } else {
        /* An eighth of the way, and the last seven units one by one: a plain
           division stops there, and the noise with it. */
#define TOWARD(v, to) ((v) += ((to) - (v)) / 8 ? ((to) - (v)) / 8 : ((to) > (v)) - ((to) < (v)))
        /* It stands until the goal is 1 dB away (the top 2), then goes there:
           following each unit of the noise coloured the whole trace again on
           every fourth frame. */
        static bool going;
        if (abs(s_auto_lo - lo) > 2 || abs(s_auto_hi - hi) > 4 ||
            abs(s_auto_top - top) > 4 || abs(s_axis_lo - axis) > 4) going = true;
        if (going) {
            TOWARD(s_auto_lo, lo);
            TOWARD(s_auto_hi, hi);
            TOWARD(s_auto_top, top);
            TOWARD(s_axis_lo, axis);
            going = abs(s_auto_lo - lo) > 1 || abs(s_auto_hi - hi) > 1 ||
                    abs(s_auto_top - top) > 1 || abs(s_axis_lo - axis) > 1;
        }
#undef TOWARD
    }
    if (s_auto_lo < 0) s_auto_lo = 0;
    if (s_auto_lo > 240) s_auto_lo = 240;
    if (s_auto_hi > 255) s_auto_hi = 255;
    if (s_auto_top > 255) s_auto_top = 255;
}

/* A source that scaled its own row is drawn as it scaled it. Stretching
   its window again turned the LoRa sweep's half-dB noise into black
   holes and a picture that flickered with every row. */
static void take_scale(const uint8_t *row, int n)
{
    if (!s_have_feed || !s_feed.scaled) { track_scale(row, n); return; }
    const float db = s_feed.top_db - s_feed.floor_db;
    const int full = s_feed.dark + (int)(36 * 255 / (db > 1 ? db : 100));
    s_auto_lo = s_feed.dark; s_auto_hi = s_feed.dark && full < 255 ? full : 255; s_auto_top = 255;
    s_axis_lo = 0;
    s_auto_seeded = false;
}

static inline uint8_t colour_of(int level)
{
    return level_colour(s_cfg.palette, level, s_light);
}

/* ------------------------------------------------------------------- claim */

/* `ready` and `hist_rows` say what the instrument holds, so they are kept where what it holds changes. */

static bool ensure_hist(void)
{
    if (s_hist) { s_st.ready = true; return true; }
    s_hist = s_history; /* Filled rows alone are readable; no bulk clear. */
    s_st.ready = true;
    return true;
}

void ls_wf_claim(ls_wf_owner_t owner, const char *label)
{
    cfg_load();
    if (owner == s_owner) return;
    /* A real zoom belongs to its source; another taking over starts at 1x.
       NONE in between is a source re-claiming after its span changed. */
    if (s_real_zoom && owner != LS_WF_OWNER_NONE && owner != s_zoom_owner) {
        if (s_zoomer) (void)s_zoomer(s_zoom_owner, 1, 0);
        s_real_zoom = false; s_zoom = 1;
    }
    static ls_wf_owner_t previous;
    if (owner != LS_WF_OWNER_NONE) {
        if (owner != previous) { s_scope.ready = false; s_cfg.paused = false; }
        previous = owner;
    }
    s_arrow.h=0;
    s_owner = owner;
    snprintf(s_label, sizeof(s_label), "%s", label ? label : "");
    s_head = 0;
    s_filled = 0;

    /* Not seeded to the extremes. */

    s_auto_seeded = false;
    s_nbins = 0;
    s_acc_primed = false;
    s_decim_n = 0;
    s_have_feed = false;
    s_have_preview = false;
    s_marker = -1; s_marker_on_mark = -1;
    s_marker_initial = owner == LS_WF_OWNER_FM || owner == LS_WF_OWNER_P25;
    memset(s_peak, 0, sizeof(s_peak));
    memset(&s_st, 0, sizeof(s_st));
    s_pending_gap = false;
    s_row_ms_n = 0;
    s_last_push_us = 0;
    /* s_filled invalidates the history in O(1). */

    if (owner != LS_WF_OWNER_NONE) ensure_hist();
    s_st.ready = (s_hist != NULL);
}

ls_wf_owner_t ls_wf_owner(void) { return s_owner; }

/* -------------------------------------------------------------------- push */

static uint32_t s_seq;

/* Whether rows are arriving, as opposed to whether anything claims
   they are. Six hundred milliseconds of grace: a slow sweep pushes a row
   every few hundred, and a mark that stuttered between rows would report a
   fault that is not there. */
static ls_fresh_t s_feed_fresh;
#define FEED_FADE_MS 600

void ls_wf_push(ls_wf_owner_t owner, const float *bins, int n,
                const ls_wf_feed_t *feed)
{
    if (owner != s_owner || !bins || n <= 0) { s_st.dropped++; return; }
    if (s_cfg.paused)                        { s_st.dropped++; return; }
    if (!ensure_hist())                      { s_st.dropped++; return; }
    s_have_preview = false;

    /* A channel mark that is new, or moved (a retune), takes the marker. */
    if (feed && feed->mark_hz && (!s_have_feed || feed->mark_hz != s_feed.mark_hz))
        s_marker_initial = true;
    const bool new_span = feed && s_have_feed && feed->live && feed->span_hz != s_feed.span_hz;
    if (new_span || (feed && s_have_feed && feed->live && feed->center_hz != s_feed.center_hz)) {
        /* Never average a bin with a different piece of RF. */
        s_acc_primed = false;
        s_decim_n = 0;
        memset(s_peak,0,sizeof(s_peak));
    }
    scale_for(feed, n < LS_WF_BINS_MAX ? n : LS_WF_BINS_MAX);
    if (feed) { s_feed = *feed; s_have_feed = true; }
    if (feed && feed->gap) { s_pending_gap = true; s_acc_primed = false; }

    /* Counted AFTER the refusals above, so it means "a row was
       accepted" and not "somebody called this". A paused waterfall or a
       claim by another owner must not look like a live feed. */
    s_seq++;

    const int dst_n = n < LS_WF_BINS_MAX ? n : LS_WF_BINS_MAX;

    /* A source that changes its resolution starts a new picture. */

    if (s_nbins && (new_span || dst_n != s_nbins)) {
        s_filled = 0;
        s_head = 0;
        s_acc_primed = false;
        memset(s_peak, 0, sizeof(s_peak));
        s_st.hist_rows = 0;
    }

    /* The running average. `want` is the smoothing depth; at 1 the
       new measurement replaces the old exactly, so AVG x1 is not an
       approximation of "off", it IS off. */
    const int32_t want = s_cfg.avg ? s_cfg.avg : 1;
    for (int i = 0; i < dst_n; i++) {
        const int lo = dst_n == n ? i : i * n / dst_n;
        int hi = dst_n == n ? i + 1 : (i + 1) * n / dst_n;
        if (hi <= lo) hi = lo + 1;
        float peak = 0.0f;
        for (int b = lo; b < hi && b < n; b++)
            if (bins[b] > peak) peak = bins[b];
        if (peak < 0.0f) peak = 0.0f;
        if (peak > 1.0f) peak = 1.0f;
        const int32_t target = (int32_t)(peak * 255.0f) << 8;
        if (!s_acc_primed || want == 1) {
            s_acc[i] = (uint16_t)target;
        } else {
            const int32_t cur = (int32_t)s_acc[i];
            s_acc[i] = (uint16_t)(cur + (target - cur) / want);
        }
    }
    s_nbins = dst_n;
    s_acc_primed = true;

    /* SPEED, and it is now the only thing that decides how often a
       row is drawn. */
    if (++s_decim_n < (s_cfg.decim ? s_cfg.decim : 1)) {
        s_st.dropped++;
        return;
    }
    s_decim_n = 0;

    s_head = (s_head + 1) % LS_WF_ROWS_MAX;
    s_origin[s_head] = s_feed.center_hz;
    s_row_gap[s_head] = s_pending_gap; s_pending_gap = false;
    uint8_t *row = s_hist[s_head];
    for (int i = 0; i < dst_n; i++) {
        const uint8_t v = (uint8_t)(s_acc[i] >> 8);
        row[i] = v;
        /* Peak decays one step a row: fast enough to follow a band that has
           gone quiet, slow enough to still be there when you look up. */
        if (v >= s_peak[i]) s_peak[i] = v;
        else if (s_peak[i]) s_peak[i]--;
    }
    if (dst_n < LS_WF_BINS_MAX)
        memset(row + dst_n, 0, (size_t)(LS_WF_BINS_MAX - dst_n));

    take_scale(row, dst_n);

    /* Measured AFTER track_scale, because the row is drawn through the
       window that row updated - anything computed before it would describe
       a picture nobody saw. */
    measure_levels(row, dst_n);

    /* The window this row was written under travels with it. */
    s_row_lo[s_head] = (uint8_t)(s_auto_lo < 0 ? 0 : s_auto_lo > 255 ? 255 : s_auto_lo);
    s_row_hi[s_head] = (uint8_t)(s_auto_hi < 0 ? 0 : s_auto_hi > 255 ? 255 : s_auto_hi);

    if (s_filled < LS_WF_ROWS_MAX) s_filled++;
    s_st.hist_rows = s_filled;
    s_st.pushes++;

    const int64_t now = esp_timer_get_time();
    if (s_last_push_us) {

        const int32_t dt = (int32_t)((now - s_last_push_us) / 1000);
        if (s_row_ms_n < 16) s_row_ms_n++;
        int32_t avg = (int32_t)s_st.row_ms;
        avg += (dt - avg) / (int32_t)s_row_ms_n;
        s_st.row_ms = (uint32_t)(avg < 0 ? 0 : avg);
    }
    s_last_push_us = now;
}

/* -------------------------------------------------------------------- draw */

bool ls_wf_newest(float *bins, int n, uint32_t *center_hz, uint32_t *span_hz, uint32_t *seq)
{
    if (!bins || !s_hist || s_filled <= 0 || !s_have_feed || n != s_nbins) return false;
    for (int i = 0; i < n; i++) bins[i] = s_hist[s_head][i] / 255.0f;
    if (center_hz) *center_hz = s_feed.center_hz;
    if (span_hz) *span_hz = s_feed.span_hz;
    if (seq) *seq = s_seq;
    return s_feed.span_hz > 0;
}

uint8_t ls_wf_zoom(void) { return s_zoom; }

static void visible_band(uint32_t *center_hz, uint32_t *span_hz);

/* To `z`: by the source where it can, centred on the marker or else on the
   middle of what is shown; otherwise by cropping the bins. */
static void zoom_to(uint8_t z)
{
    if (s_interactive && s_scope.mark) s_scope.offset = 0;
    /* Asking a radio for less of its band lets go of the picture until the
       first row of it, and the owner with it: still that radio's to zoom. */
    const ls_wf_owner_t owner = s_owner == LS_WF_OWNER_NONE && s_real_zoom ? s_zoom_owner : s_owner;
    if (s_zoomer && owner != LS_WF_OWNER_NONE) {
        uint32_t at = ls_wf_marker_hz();
        if (s_interactive && s_scope.offset) at=0;
        else if (!at) visible_band(&at, NULL);
        if (s_zoomer(owner, z, z > 1 ? at : 0)) {
            s_zoom = z; s_real_zoom = z > 1; s_zoom_owner = owner;
            return;
        }
    }
    if (s_real_zoom) {
        /* As close as this source looks: from here round to the whole again,
           not to a crop of it that is coarser than what was on show. */
        if (s_zoomer) (void)s_zoomer(s_zoom_owner, 1, 0);
        z = 1;
    }
    s_real_zoom = false;
    s_zoom = z > 4 ? 1 : z;
}

static void zoom_step(void)
{
    const uint8_t top = s_real_zoom || (s_zoom == 1 && s_zoomer && s_owner != LS_WF_OWNER_NONE) ? 32 : 4;
    zoom_to(s_zoom >= top ? 1 : (uint8_t)(s_zoom * 2));
}

/* Return the centered source-bin window and its actual frequency span. */
/* Called per cell and per column, so the window is remembered for the
   (bins, zoom) it was worked out for rather than divided out every time. */
static void visible_bins(int *first, int *count)
{
    static int c_bins = -1, c_zoom = -1, c_first, c_count;
    const int key = s_real_zoom ? 1 : s_zoom;
    if (s_nbins != c_bins || key != c_zoom) {
        int n = s_nbins;
        if (n < 1) n = 1;
        int factor = s_real_zoom ? 1 : s_zoom ? s_zoom : 1;
        if (factor > n) factor = n;
        int visible = n / factor;
        if (visible < 1) visible = 1;
        c_first = (n - visible) / 2;
        c_count = visible;
        c_bins = s_nbins;
        c_zoom = key;
    }
    *first = c_first + s_shift;
    *count = c_count;
}

static void visible_band(uint32_t *center_hz, uint32_t *span_hz)
{
    if (!s_have_feed) {
        if (center_hz) *center_hz = 0;
        if (span_hz) *span_hz = 0;
        return;
    }
    int first, count;
    visible_bins(&first, &count);
    const int n = s_nbins > 0 ? s_nbins : 1;
    const int64_t center_delta = (int64_t)s_feed.span_hz *
        (2LL * first + count - n) / (2LL * n);
    int64_t center = (int64_t)s_feed.center_hz + center_delta;
    if (center < 0) center = 0;
    if (center > UINT32_MAX) center = UINT32_MAX;
    if (center_hz) *center_hz = (uint32_t)center;
    if (span_hz) *span_hz = (uint32_t)((uint64_t)s_feed.span_hz * count / n);
}

/* Display column to history bin. The history holds whatever the source gave
   us; the panel has whatever columns it has. One mapping, used by the
   spectrum, the waterfall and the marker readout, so the three cannot
   disagree about which bin a column is. */
static inline int bin_for_col(int x, int w)
{
    if (w <= 1 || s_nbins <= 0) return 0;
    int first, count;
    visible_bins(&first, &count);
    int b = first + x * count / w;
    const int end = first + count;
    return b < end ? b : end - 1;
}

/* Offset into an older row for the same RF bin on the newest axis.
   Never shift the stored samples, even after a hundred direction changes. */
static int row_delta(int idx)
{
    if (!s_feed.live || !s_feed.span_hz || s_origin[idx]==s_feed.center_hz) return 0;
    const int64_t hz = (int64_t)s_feed.center_hz - s_origin[idx];
    if (hz >= s_feed.span_hz || hz <= -(int64_t)s_feed.span_hz) return s_nbins;
    return (int)ls_wf_steps(hz * s_nbins, s_feed.span_hz);
}

static uint8_t sample(int row_back, int col, int w)
{
    if (!s_hist || s_filled <= 0) return 0;
    if (row_back >= s_filled) return 0;
    const int idx = (s_head - row_back + LS_WF_ROWS_MAX * 2) % LS_WF_ROWS_MAX;
    const int shift = row_delta(idx);
    const int lo = bin_for_col(col, w)+shift;
    const int hi = bin_for_col(col + 1, w)+shift;
    const uint8_t *r = s_hist[idx];
    if (lo < 0 || lo >= s_nbins) return 0;
    uint8_t v = r[lo];
    for (int b = lo + 1; b <= hi && b < s_nbins; b++)
        if (r[b] > v) v = r[b];
    return v;
}

void ls_wf_preview(ls_wf_owner_t owner, const float *bins, int n,
                   const ls_wf_feed_t *feed)
{
    if (owner != s_owner || !bins || n < 1 || n > LS_WF_BINS_MAX ||
        s_cfg.paused || !ensure_hist()) return;
    for (int i = 0; i < n; ++i) {
        float value = bins[i] < 0 ? 0 : bins[i] > 1 ? 1 : bins[i];
        s_preview[i] = (uint8_t)(value * 255);
    }
    scale_for(feed, n);
    s_nbins = n;
    s_have_preview = true;
    if (feed) { s_feed = *feed; s_have_feed = true; }
    if (feed && feed->gap) { s_pending_gap = true; s_acc_primed = false; }
    take_scale(s_preview, n);
}

/* The scale stands on the picture, from its first column, in the third row
   down at the most: the row above the plot holds the frequencies. Answers the
   rows it wrote in. */
LS_COLD static int draw_power_axis(tui_surface *sf, tui_rect r, int16_t rows[3], int *x0, int *x1)
{
    if (r.w < 30 || r.h < 4 || !s_have_feed) return 0;
    int n = 0;
    rows[n++] = 1;
    if (r.h >= 9) rows[n++] = (int16_t)(r.h / 2);
    if (r.h >= 6) rows[n++] = (int16_t)(r.h - 2);
    const uint8_t attr = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    const int lo = s_axis_lo, hi = s_auto_top > lo + 16 ? s_auto_top : lo + 16;
    /* At the far edge while the dial is in the first columns. */
    const bool far = s_interactive && scope_col(s_dial, s_center, s_width, r.w) >= 0 &&
                     scope_col(s_dial, s_center, s_width, r.w) < 9;
    *x0 = r.w; *x1 = 0;
    for (int i = 0; i < n; i++) {
        const float raw = hi - (hi - lo) * (rows[i] + 0.5f) / r.h;
        const float db = s_feed.floor_db + raw / 255.0f * (s_feed.top_db - s_feed.floor_db);
        char label[16];
        snprintf(label, sizeof(label), "%.0f%s", (double)db, i ? "" : s_feed.over_floor ? " dB" :
                 s_owner == LS_WF_OWNER_LORA && !s_feed.iq && !s_feed.full_scale ? " dBm" : " dBFS");
        const int len = (int)strlen(label), x = far ? r.w - len : 0;
        tui_put_str(sf, r, r.x + x, r.y + rows[i], label, attr);
        if (x < *x0) *x0 = x;
        if (x + len > *x1) *x1 = x + len;
    }
    return n;
}

LS_COLD static void spectrum_cells(tui_surface *sf, tui_rect r)
{
    for (int x = 0; x < r.w; x++) {
        if (bin_for_col(x, r.w) < 0 || bin_for_col(x, r.w) >= s_nbins) continue;
        uint8_t raw = sample(0, x, r.w);
        if (s_have_preview) {
            raw = 0;
            for (int i = bin_for_col(x, r.w);
                 i <= bin_for_col(x + 1, r.w) && i < s_nbins; ++i)
                if (s_preview[i] > raw) raw = s_preview[i];
        }
        const int hgt = height_of(raw);
        const int eighths = hgt * (r.h * 8) / 15;
        const int whole = eighths / 8, rem = eighths % 8;
        /* Height says how strong, colour says the same thing the waterfall
           below is saying about that column - so a stripe in the history
           and the bar above it are the same colour and read as one signal. */
        const uint8_t c = colour_of(level_of(raw));

        for (int y = 0; y < whole && y < r.h; y++)
            tui_put_char(sf, r, r.x + x, r.y + r.h - 1 - y, LS_TUI_TRACE(8),
                         TUI_ATTR(c, TUI_BLACK));
        if (rem && whole < r.h)
            tui_put_char(sf, r, r.x + x, r.y + r.h - 1 - whole,
                         LS_TUI_TRACE(rem), TUI_ATTR(c, TUI_BLACK));

        if (s_cfg.peak_hold) {
            const int plvl = height_of(s_peak[bin_for_col(x, r.w)]);
            const int py = r.h - 1 - (plvl * (r.h - 1) / 15);
            if (py >= 0 && py < r.h && plvl > hgt)
                tui_put_char(sf, r, r.x + x, r.y + py, LS_TUI_TRACE(1),
                             TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
    }
}

LS_COLD static void spectrum_marks(tui_surface *sf, tui_rect r)
{
    if (s_interactive)
        scope_lines(sf, r, s_dial, s_center, s_width,
                    scope_col(s_scope.mark, s_center, s_width, r.w));
    else if (s_marker >= 0 && s_marker < r.w) {
        int cw=0;
        ls_tui_geometry(NULL,NULL,&cw,NULL);
        scope_overlay(sf,r,s_marker*cw+cw/2,cw,-1);
    }
}

static void draw_spectrum(tui_surface *sf, tui_rect r)
{
    ls_ink_keep(r);              /* a scope stays on black in any scheme */
    if (r.h < 1 || r.w < 4) return;
    spectrum_cells(sf, r);
    int16_t rows[3];
    int x0, x1;
    draw_power_axis(sf, r, rows, &x0, &x1);
    /* The marker is drawn last so it is never hidden by a strong bin. */
    spectrum_marks(sf, r);
}

/* The ten-step ASCII density ramp, which is older than any of this. */

static const char ASCII_RAMP[10] = { '.', ',', ':', ';', '=', '+',
                                     '*', '%', '#', '@' };

static char grain_glyph(int level)
{
    switch (s_cfg.grain) {
    case LS_WF_GRAIN_ASCII: {
        int i = level * 10 / 16;
        if (i < 0) i = 0;
        if (i > 9) i = 9;
        return ASCII_RAMP[i];
    }
    case LS_WF_GRAIN_BARS:
        /* Eighth-height, so a cell fills from the bottom. Level 15 is a full
           cell, which is the same glyph the spectrum's tallest bar uses -
           deliberately, because they are saying the same thing. */
        return LS_TUI_TRACE(level >= 15 ? 8 : (level * 8 / 15) + 1);
    default:
        /* Five steps, not four starting at a quarter: the old ramp put
           levels 1..4 all on the 25% shade, so the bottom third of the
           scale was one flat wash. */
        return level >= 11 ? LS_TUI_SHADE_FULL
             : level >= 7  ? LS_TUI_SHADE_75
             : level >= 4  ? LS_TUI_SHADE_50
                           : LS_TUI_SHADE_25;
    }
}

/* A waterfall that is not scrolling says why. */

#define STALL_QUIET_MS 1500

/* Starved means late by the source's own clock, not by a constant. */

static uint32_t stall_after_ms(void)
{
    const uint64_t own = s_have_feed ? 2ull * s_feed.period_ms : 0;
    if (own <= STALL_QUIET_MS) return STALL_QUIET_MS;
    return own > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)own;
}

/* Sideways with a keyboard every key of the strip is there, not on the glass. */
static bool keys_fitted(void)
{
    return ls_tui_is_wide() && ls_tui_keyboard_mode() && !ls_tui_compact() && !ls_tui_is_square();
}

static void draw_stall(tui_surface *sf, tui_rect r)
{
    if (r.h < 1 || r.w < 12) return;

    char msg[48];
    uint8_t at;
    if (s_cfg.paused) {
        snprintf(msg, sizeof(msg), " %s ", ls_tr("HELD"));
        at = TUI_ATTR(TUI_BLACK, TUI_YELLOW);
    } else if (s_last_push_us &&
               (esp_timer_get_time() - s_last_push_us) / 1000 >
                   (int64_t)stall_after_ms()) {
        const uint32_t ms =
            (uint32_t)((esp_timer_get_time() - s_last_push_us) / 1000);
        LS_SNPRINTF(t_ls_waterfall_no_rows_for_u, msg, sizeof(msg), " no rows for %u.%us ",
                 (unsigned)(ms / 1000), (unsigned)((ms % 1000) / 100));
        at = TUI_ATTR(TUI_BLACK, TUI_RED);
    } else {
        return;
    }

    const int len = (int)strlen(msg);
    if (len > r.w) return;
    tui_put_str(sf, r, r.x + (r.w - len) / 2, r.y + r.h / 2, msg, at);
}

static void draw_falls(tui_surface *sf, tui_rect r)
{
    ls_ink_keep(r);              /* a scope stays on black in any scheme */
    if (r.h < 1 || r.w < 4) return;

    const int per_cell = (s_cfg.grain == LS_WF_GRAIN_DENSE) ? 2 : 1;

    for (int y = 0; y < r.h; y++) {
        for (int x = 0; x < r.w; x++) {
            int back = y * per_cell;
            if (x == 0 && back < s_filled &&
                (s_row_gap[(s_head - back + LS_WF_ROWS_MAX) % LS_WF_ROWS_MAX] ||
                 (per_cell == 2 && back + 1 < s_filled &&
                  s_row_gap[(s_head - back - 1 + LS_WF_ROWS_MAX) % LS_WF_ROWS_MAX]))) {
                tui_put_char(sf, r, r.x, r.y + y, '!', TUI_ATTR(TUI_YELLOW, TUI_BLACK));
                continue;
            }
            if (bin_for_col(x, r.w) < 0 || bin_for_col(x, r.w) >= s_nbins) continue;
            if (per_cell == 2) {
                const int a = level_in_row(sample(y * 2,     x, r.w), y * 2);
                const int b = level_in_row(sample(y * 2 + 1, x, r.w), y * 2 + 1);
                if (!a && !b) continue;
                tui_put_char(sf, r, r.x + x, r.y + y, LS_TUI_BLOCK_UPPER,
                             TUI_ATTR(colour_of(a), colour_of(b)));
            } else {
                /* Through the row's own window, not this frame's. */
                const int a = level_in_row(sample(y, x, r.w), y);
                if (a <= 1) continue;     /* the floor's floor stays black */
                tui_put_char(sf, r, r.x + x, r.y + y, grain_glyph(a),
                             TUI_ATTR(colour_of(a), TUI_BLACK));
            }
        }
    }

    if (s_interactive)
        scope_lines(sf, r, s_dial, s_center, s_width,
                    scope_col(s_scope.mark, s_center, s_width, r.w));
    else if (s_marker >= 0 && s_marker < r.w) {
        int cw=0;
        ls_tui_geometry(NULL,NULL,&cw,NULL);
        scope_overlay(sf,r,s_marker*cw+cw/2,cw,-1);
    }
}

static void fmt_mhz(char *buf, size_t cap, uint32_t hz)
{
    snprintf(buf, cap, "%u.%03u", (unsigned)(hz / 1000000u),
             (unsigned)((hz % 1000000u) / 1000u));
}

static uint8_t peak_now(void);
static uint32_t s_header_hz;

uint32_t ls_wf_header_frequency(void) { return s_header_hz; }

static uint32_t header_dial(const ls_wf_header_t *header)
{
    if (header && header->dial_hz) return header->dial_hz;
    if (s_interactive && s_dial) return s_dial;
    if (!s_have_feed) return 0;
    return s_feed.mark_hz ? s_feed.mark_hz : s_feed.center_hz;
}

static void draw_header(tui_surface *sf, tui_rect r, const ls_wf_header_t *header)
{
    if (r.w < 24) return;
    uint32_t center, span;
    visible_band(&center, &span);
    const uint32_t half = span / 2;
    int left = r.x, right = r.x + r.w;
    /* A lens in the line: the dial ends left of it, the source begins right of it. */
    tui_rect lens;
    const bool cut = ls_tui_cutout(&lens) && r.y >= lens.y && r.y < lens.y + lens.h &&
                     lens.x > left && lens.x + lens.w < right;
    if (s_have_feed && span && (!cut || (lens.x - left >= 20 && right - lens.x - lens.w >= 18))) {
        char lo[16], hi[16];
        fmt_mhz(lo, sizeof(lo), center > half ? center - half : 0);
        fmt_mhz(hi, sizeof(hi), UINT32_MAX - center < half ? UINT32_MAX : center + half);
        tui_put_str(sf, r, left, r.y, lo, LS_ATTR_DIM);
        left += (int)strlen(lo) + 1;
        right -= (int)strlen(hi);
        tui_put_str(sf, r, right--, r.y, hi, LS_ATTR_DIM);
    }
    const uint32_t hz = header_dial(header);
    if (!hz) return;
    char freq[16];
    const int digits = snprintf(freq, sizeof(freq), "%u.%06u", (unsigned)(hz / 1000000),
                                (unsigned)(hz % 1000000));
    if (right - left < digits) return;
    const char *mode = header && header->mode ? header->mode : s_label;
    int mode_w = (int)strlen(mode);
    if (mode_w + 1 > right - left - digits) mode_w = 0;
    const int text_w = digits + (mode_w ? mode_w + 1 : 0);
    int meter_w = right - left - text_w - 1;
    if (meter_w > 9) meter_w = 9;
    const int width = text_w + (meter_w > 0 ? meter_w + 1 : 0);
    int x = left + (right - left - width) / 2, mx = x + digits + 1;
    if (cut) {
        x = lens.x - 1 - digits;
        if (x < left) return;
        mx = lens.x + lens.w + 1;
        if (mx + mode_w > right) mode_w = 0;
        meter_w = right - mx - mode_w - 1;
        if (meter_w > 9) meter_w = 9;
    }
    tui_put_str(sf, r, x, r.y, freq, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    s_header_hz = hz;
    if (mode_w)
        tui_put_str(sf, r, mx, r.y, mode, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    if (meter_w > 0) {
        const bool measured = header && header->level_pct >= 0;
        const int level = measured ? header->level_pct : peak_now() * 100 / 255;
        const uint8_t hue = measured ? header->level_colour : TUI_GREEN;
        const int bars = (level * meter_w + 50) / 100;
        for (int i = 0; i < meter_w; i++)
            tui_put_char(sf, r, mx + mode_w + !!mode_w + i, r.y, i < bars ? '|' : '.',
                         TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    }
    if (header && header->dial_hit) {
        int ch;
        ls_tui_geometry(NULL, NULL, NULL, &ch);
        if (ch > 0) *header->dial_hit = tui_rect_make(x, r.y, digits, (44 + ch - 1) / ch);
    }
}

/* The column a frequency falls in on the visible band: ls_wf_marker_hz's
   inverse, so a mark set from hz reads back as that hz. */
static int col_for_hz(uint32_t hz, int w)
{
    uint32_t center, span;
    visible_band(&center, &span);
    if (!span || w <= 0) return w > 0 ? w / 2 : 0;
    const int64_t off = (int64_t)hz - ((int64_t)center - span / 2);
    int64_t c = off * w / span;
    if (c < 0) c = 0;
    if (c > w - 1) c = w - 1;
    return (int)c;
}

/* The marker is where the feed put it, on the dial. The middle of a span
   falls between two columns, so a crop leaves it there; a mark elsewhere
   changes column with the zoom. */
static bool marker_home(void)
{
    return s_have_feed && s_marker >= 0 && s_marker == s_marker_on_mark &&
           (!s_feed.mark_hz || s_zoom == s_marker_on_mark_zoom);
}
/* Its pixel in a picture `w` wide, -1 for none. */
static int marker_px(int w, int cw)
{
    if (s_marker < 0 || s_marker >= s_plot_rect.w) return -1;
    if (!marker_home()) return s_marker * cw + cw / 2 - 1;
    uint32_t center, span;
    visible_band(&center, &span);
    return scope_col(ls_wf_marker_hz(), center, span, w);
}
uint32_t ls_wf_marker_hz(void)
{
    if (s_interactive) return s_scope.mark ? s_scope.mark : s_dial;
    if (s_marker < 0 || s_marker >= s_plot_rect.w || !s_have_feed || !s_feed.span_hz) return 0;
    /* Still on the channel mark: the channel itself, not its column's middle
       (a 576 kHz span is ~5 kHz a column). */
    if (marker_home()) return s_feed.mark_hz ? s_feed.mark_hz : s_feed.center_hz;
    const int w = s_plot_rect.w > 0 ? s_plot_rect.w : 1;
    uint32_t center, span;
    visible_band(&center, &span);
    const int64_t off = (int64_t)span * (s_marker * 2 + 1) / (2 * w);
    const int64_t hz = (int64_t)center - span / 2 + off;
    return hz > 0 && hz <= UINT32_MAX ? (uint32_t)hz : 0;
}

/* How strong the strongest thing on the band is, as a number. */

static uint8_t peak_now(void)
{
    if (s_have_preview) {
        uint8_t top = 0;
        for (int i = 0; i < s_nbins; ++i)
            if (s_preview[i] > top) top = s_preview[i];
        return top;
    }
    if (!s_hist || s_filled <= 0 || s_plot_rect.w <= 0) return 0;
    uint8_t top = 0;
    for (int x = 0; x < s_plot_rect.w; x++) {
        const uint8_t v = sample(0, x, s_plot_rect.w);
        if (v > top) top = v;
    }
    return top;
}

/* Returns the columns used, so the caller can keep what follows clear of it. */
static int draw_level_meter(tui_surface *sf, tui_rect r, int x)
{
    if (x + 20 > r.x + r.w) return 0;                 /* no room; the row has other jobs */
    const uint8_t raw = peak_now();

    char val[12];
    if (s_have_feed && s_feed.top_db > s_feed.floor_db) {
        const float db = s_feed.floor_db +
            (s_feed.top_db - s_feed.floor_db) * ((float)raw / 255.0f);
        snprintf(val, sizeof(val), "%d %s", (int)db, s_feed.over_floor ? "dB" : s_owner == LS_WF_OWNER_LORA && !s_feed.iq && !s_feed.full_scale ? "dBm" : "dBFS");
    } else {
        snprintf(val, sizeof(val), "%d%%", raw * 100 / 255);
    }

    const uint8_t lab = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    tui_put_str(sf, r, x, r.y, "PK", lab);
    tui_put_str(sf, r, x + 3, r.y, val,
                TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));

    /* Six rising traces, the same reading MESH's signal meter and P25's own
       gauge use, so a level looks like a level wherever it appears. */
    const int bar_x = x + 4 + (int)strlen(val);
    for (int i = 0; i < 6; i++) {
        const int h = 2 + i;                       /* 2..7 eighths */
        const bool lit = raw >= (uint8_t)((i + 1) * 255 / 7);
        const uint8_t hue = i >= 4 ? TUI_RED : i >= 2 ? TUI_YELLOW : TUI_GREEN;
        tui_put_char(sf, r, bar_x + i, r.y, LS_TUI_TRACE(h),
                    TUI_ATTR(lit ? (hue | TUI_BRIGHT) : (TUI_BLACK | TUI_BRIGHT),
                             TUI_BLACK));
    }
    return (bar_x + 6) - x;
}

static void draw_readout(tui_surface *sf, tui_rect r, bool confirm)
{
    char buf[96];
    const uint8_t dim = LS_ATTR_DIM;
    const uint8_t hot = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);

    if(esp_timer_get_time()<s_tune_note_until) {
        tui_put_str(sf,r,r.x,r.y,s_tune_note,hot);return;
    }
    int text_end = r.x;
    if (s_interactive && (s_scope.mark || s_shift || s_scope.offset)) {
        const int extra = (s_nbins - (s_real_zoom ? s_nbins : s_nbins / s_zoom)) / 2;
        const char *edge = abs(s_shift) > extra ? "  TUNE for more" : "";
        const uint32_t at = s_scope.mark ? s_scope.mark : s_center;
        if (!confirm || at != ls_wf_pending()) {
            snprintf(buf, sizeof(buf), "%s %u.%06u MHz%s", s_scope.mark ? "MARK" : "VIEW",
                     (unsigned)(at/1000000), (unsigned)(at%1000000), edge);
            tui_put_str(sf, r, r.x, r.y, buf, hot);
            text_end += (int)strlen(buf);
        }
    } else if (s_marker >= 0) {
        const uint32_t hz = ls_wf_marker_hz();
        const uint8_t raw = sample(0, s_marker, s_plot_rect.w);
        /* Report the level in the source's own dB when it told us what its
           ends mean, and as a fraction when it did not. Inventing a dBm here
           would be the same class of claim the project already refuses. */
        char lvl[24];
        if (s_have_feed && s_feed.top_db > s_feed.floor_db) {
            const float db = s_feed.floor_db +
                (s_feed.top_db - s_feed.floor_db) * ((float)raw / 255.0f);
            snprintf(lvl, sizeof(lvl), "%d %s", (int)db, s_feed.over_floor ? "dB" : s_owner == LS_WF_OWNER_LORA && !s_feed.iq && !s_feed.full_scale ? "dBm" : "dBFS");
        } else {
            snprintf(lvl, sizeof(lvl), "%d%%", raw * 100 / 255);
        }
        char mhz[16];
        fmt_mhz(mhz, sizeof(mhz), hz);
        if (hz == s_header_hz)
            snprintf(buf, sizeof(buf), "%s", lvl);
        else if (s_interactive)
            snprintf(buf,sizeof(buf),"ON %u.%06u MHz  %s",(unsigned)(hz/1000000),(unsigned)(hz%1000000),lvl);
        else snprintf(buf, sizeof(buf), "MARK %s MHz  %s", mhz, lvl);
        tui_put_str(sf, r, r.x, r.y, buf, hot);
        text_end += (int)strlen(buf);
    } else if (s_have_feed && s_feed.note) {
        tui_put_str(sf, r, r.x, r.y, s_feed.note, dim);
        text_end += (int)strlen(s_feed.note);
    }

    const int meter_x = text_end + 2;
    const int meter = draw_level_meter(sf, r, meter_x);
    const int stats_left = meter ? meter_x + meter : text_end;

    /* The instrument reports its own cost. A waterfall that starves the
       decoder is worse than no waterfall, and this is the number that says
       whether it is doing that. */

    const bool feeding = ls_fresh(&s_feed_fresh, s_seq, FEED_FADE_MS) > 0;
    LS_SNPRINTF(t_ls_waterfall_c_s_dx_d, buf, sizeof(buf), "%c %s  %dx%d  %lu us  row %lu ms  %lu drop",
             ls_motion_pip(feeding),
             s_label[0] ? s_label : "-", s_st.bins, s_st.rows,
             (unsigned long)s_st.draw_us, (unsigned long)s_st.row_ms,
             (unsigned long)s_st.dropped);
    int x = r.x + r.w - (int)strlen(buf);
    if (x > stats_left) tui_put_str(sf, r, x, r.y, buf, dim);
}

/* ---------------------------------------------------------------- controls */

static const char *split_name(void)
{
    switch (s_cfg.split_pct) {
    case 0:   return "FALL";
    case 25:  return "1/4";
    case 50:  return "1/2";
    case 75:  return "3/4";
    default:  return "SPEC";
    }
}

static const char *const GRAIN_NAME[LS_WF_GRAIN__COUNT] = {
    "pixel", "ascii", "dense", "bars", "smooth"
};

/* One knob for contrast, because it was already there twice and named neither time. */

typedef struct { const char *name; int8_t ref; uint8_t range; } wf_contrast_t;
static const wf_contrast_t CONTRAST[] = {
    { "soft", 0, 16 },
    { "norm", 0, 12 },
    { "hard", 2,  8 },
    { "max",  4,  4 },
};
#define N_CONTRAST ((int)(sizeof(CONTRAST) / sizeof(CONTRAST[0])))

static const char *contrast_name(void)
{
    for (int i = 0; i < N_CONTRAST; i++)
        if (s_cfg.ref == CONTRAST[i].ref && s_cfg.range == CONTRAST[i].range)
            return CONTRAST[i].name;
    return "cust";
}

static void contrast_step(void)
{

    int at = -1;
    for (int i = 0; i < N_CONTRAST; i++)
        if (s_cfg.ref == CONTRAST[i].ref && s_cfg.range == CONTRAST[i].range)
            at = i;
    const wf_contrast_t *next = &CONTRAST[(at + 1) % N_CONTRAST];
    s_cfg.ref = next->ref;
    s_cfg.range = next->range;
}

void ls_rf_buttons(ls_btn_t *b, char v[][12])
{
    snprintf(v[0], 12, "%s", split_name());
    snprintf(v[1], 12, "%+d", s_cfg.ref);
    snprintf(v[2], 12, "%d", s_cfg.range);
    snprintf(v[3], 12, "%s", PAL_NAME[s_cfg.palette < LS_WF_PAL__COUNT
                                      ? s_cfg.palette : 0]);
    /* Two controls, two vocabularies, because they are two
       different things now. AVG counts sweeps blended into a row; SPEED is
       a fraction of full scroll, and "full" says so in a word. */
    if (s_cfg.avg <= 1) snprintf(v[4], 12, "off");
    else                snprintf(v[4], 12, "x%d", s_cfg.avg);
    if (s_cfg.decim <= 1) snprintf(v[5], 12, "full");
    else                  snprintf(v[5], 12, "1/%d", s_cfg.decim);
    snprintf(v[6], 12, "%s", s_cfg.peak_hold ? "ON" : "off");
    snprintf(v[7], 12, "%s", s_cfg.paused ? "HELD" : "run");
    snprintf(v[8], 12, "%s", GRAIN_NAME[s_cfg.grain < LS_WF_GRAIN__COUNT
                                        ? s_cfg.grain : 0]);
    snprintf(v[9], 12, "%s", contrast_name());

    b[0] = (ls_btn_t){ "SPLIT", v[0], 's', false, false };
    /* I, not R or O: those are RADIO and OPTIONS on every screen this strip
       is drawn on. UP and DOWN still step it. */
    b[1] = (ls_btn_t){ "REF",   v[1], 'i', false, false };
    b[2] = (ls_btn_t){ "RANGE", v[2], 'g', false, false };
    b[3] = (ls_btn_t){ "COLOR", v[3], 'p', false, false };
    b[4] = (ls_btn_t){ "AVG",   v[4], 'a', false, false };
    b[5] = (ls_btn_t){ "SPEED", v[5], 'd', false, false };
    b[6] = (ls_btn_t){ "PEAK",  v[6], 'k', s_cfg.peak_hold, false };
    b[7] = (ls_btn_t){ "HOLD",  v[7], 'h', s_cfg.paused, false };

    b[8] = (ls_btn_t){ "DETAIL", v[8], 'f', false, false };

    b[9] = (ls_btn_t){ "CNTRST", v[9], 'c', false, false };
    uint32_t hz=ls_wf_marker_hz();
    if (hz) fmt_mhz(v[10],12,hz);
    else snprintf(v[10],12,"no mark");
    b[10]=(ls_btn_t){ls_tui_is_wide()?"TUNE":"TUNE MARK",v[10],'y',false,!hz||!s_tuner};
    snprintf(v[11], 12, "%ux", s_zoom);
    b[11] = (ls_btn_t){ "ZOOM", v[11], 'z', false, false };
}

static const char *s_tune_reason;
void ls_wf_tune_reason(const char *reason) { s_tune_reason = reason; }

LS_COLD static void act(int i)
{
    cfg_load();
    bool save = true;
    switch (i) {
    case 0: s_cfg.split_pct = (uint8_t)((s_cfg.split_pct + 25) % 125); break;
    case 1: s_cfg.ref = (int8_t)(s_cfg.ref >= 8 ? -8 : s_cfg.ref + 2);  break;
    case 2: s_cfg.range = (uint8_t)(s_cfg.range <= 4 ? 16 : s_cfg.range - 4); break;
    case 3: s_cfg.palette = (uint8_t)((s_cfg.palette + 1) % LS_WF_PAL__COUNT); break;
    case 4: s_cfg.avg = (uint8_t)(s_cfg.avg >= 8 ? 1 : s_cfg.avg * 2); break;
    case 5: s_cfg.decim = (uint8_t)(s_cfg.decim >= 8 ? 1 : s_cfg.decim * 2); break;
    case 6: s_cfg.peak_hold = !s_cfg.peak_hold; memset(s_peak, 0, sizeof(s_peak)); break;
    case 7: s_cfg.paused = !s_cfg.paused; break;
    case 8: s_cfg.grain = (uint8_t)((s_cfg.grain + 1) % LS_WF_GRAIN__COUNT);
            break;
    case 9: contrast_step(); break;
    case 10: {
        uint32_t hz=ls_wf_marker_hz();
        if (s_interactive && !s_scope.mark && s_scope.offset) {
            s_scope.offset=0;
            break;
        }
        if(!hz||!s_tuner)break;
        s_tune_reason = NULL;
        bool ok=s_tuner(s_owner,hz);
        snprintf(s_tune_note,sizeof(s_tune_note),ok?"Tune requested: %.6f MHz":"Tune unavailable: %.6f MHz",hz/1e6);
        if (!ok && s_tune_reason) snprintf(s_tune_note,sizeof(s_tune_note),"%s",s_tune_reason);
        s_tune_note_until=esp_timer_get_time()+2500000;
        if (ok) {
            s_cfg.paused = false;
            s_marker = s_plot_rect.w/2;
            if (s_interactive) { s_scope.mark = 0; s_scope.offset = 0; }
        }
        break;
    }
    case 11: zoom_step(); save = false; break;
    default: break;
    }
    if (save) cfg_save();
}

/* OPTIONS: the buttons above as rows. TUNE MARK is not a setting and stays
   on the strip. */
static void o_wf_show(const ls_opt_t *o, char *out, size_t n)
{
    if (o->arg == 10) {
        snprintf(out, n, "%ux", s_zoom);
        return;
    }
    ls_btn_t b[LS_WF_BTNS];
    char v[LS_WF_BTNS][12];
    ls_rf_buttons(b, v);
    snprintf(out, n, "%s", v[o->arg]);
}
static double o_num(const ls_opt_t *o)
{
    switch (o->arg) {
    case 0: return s_cfg.split_pct;
    case 1: return s_cfg.ref;
    case 2: return s_cfg.range;
    case 4: return s_cfg.avg == 8 ? 3 : s_cfg.avg == 4 ? 2 : s_cfg.avg == 2 ? 1 : 0;
    case 5: return s_cfg.decim == 8 ? 3 : s_cfg.decim == 4 ? 2 : s_cfg.decim == 2 ? 1 : 0;
    default: return 0;
    }
}
static void o_set_num(const ls_opt_t *o, double v)
{
    if (v < o->lo) v = o->lo;
    if (v > o->hi) v = o->hi;
    switch (o->arg) {
    case 0: s_cfg.split_pct = (uint8_t)((int)(v / 25) * 25); break;
    case 1: s_cfg.ref = (int8_t)v; break;
    case 2: s_cfg.range = (uint8_t)v; break;
    case 4: s_cfg.avg = (uint8_t)(1u << (int)v); break;
    case 5: s_cfg.decim = (uint8_t)(1u << (int)v); break;
    }
    cfg_save();
}
static int o_get(const ls_opt_t *o)
{
    switch (o->arg) {
    case 3: return s_cfg.palette;
    case 6: return s_cfg.peak_hold;
    case 7: return s_cfg.paused;
    case 8: return s_cfg.grain;
    case 10: { int v = 0; while ((1u << v) < s_zoom && v < 5) v++; return v; }
    default:
        for (int i = 0; i < N_CONTRAST; i++)
            if (s_cfg.ref == CONTRAST[i].ref && s_cfg.range == CONTRAST[i].range) return i;
        return 0;
    }
}
static void o_set(const ls_opt_t *o, int v)
{
    switch (o->arg) {
    case 3: s_cfg.palette = v; break;
    case 6: s_cfg.peak_hold = v; memset(s_peak, 0, sizeof(s_peak)); break;
    case 7: s_cfg.paused = v; break;
    case 8: s_cfg.grain = v; break;
    case 9: s_cfg.ref = CONTRAST[v].ref; s_cfg.range = CONTRAST[v].range; break;
    case 10: zoom_to((uint8_t)(1u << (v < 0 ? 0 : v > 5 ? 5 : v))); return;
    }
    cfg_save();
}
static const char *const CONTRAST_NAME[] = {"soft", "norm", "hard", "max"};
static const char *const ZOOM_NAME[] = {"1x", "2x", "4x", "8x", "16x", "32x"};
#define WF_LEVEL(l, i, low, high, inc) { .label = (l), .kind = LS_OPT_LEVEL, .arg = (i), \
    .num = o_num, .set_num = o_set_num, .lo = (low), .hi = (high), .step = (inc), .show = o_wf_show }
#define WF_CHOICE(l, i, k, labels, count) { .label = (l), .kind = (k), .arg = (i), \
    .names = (labels), .n = (count), .get = o_get, .set = o_set, .show = o_wf_show }
static const ls_opt_t OPT_WF[] = {
    WF_LEVEL("REF", 1, -8, 8, 2), WF_LEVEL("RANGE", 2, 4, 16, 4),
    WF_CHOICE("CONTRAST", 9, LS_OPT_CYCLE, CONTRAST_NAME, N_CONTRAST),
    WF_CHOICE("COLOR", 3, LS_OPT_CYCLE, PAL_NAME, LS_WF_PAL__COUNT),
    WF_CHOICE("DETAIL", 8, LS_OPT_CYCLE, GRAIN_NAME, LS_WF_GRAIN__COUNT),
    WF_LEVEL("AVG", 4, 0, 3, 1), WF_LEVEL("SPEED", 5, 0, 3, 1),
    WF_CHOICE("PEAK", 6, LS_OPT_TOGGLE, NULL, 2), WF_LEVEL("SPLIT", 0, 0, 100, 25),
    WF_CHOICE("HOLD", 7, LS_OPT_TOGGLE, NULL, 2),
    WF_CHOICE("ZOOM", 10, LS_OPT_CYCLE, ZOOM_NAME, 6),
    LS_RFFE_MENUS,
};
#undef WF_LEVEL
#undef WF_CHOICE
static const ls_opt_ctx_t CTX_WF = { .name = "WATERFALL", .job = LS_RSEL_WATERFALL, .radio = LS_RSEL_NONE,
                                     LS_OPT_ROWS(OPT_WF), .tag = "DISPLAY" };
const ls_opt_ctx_t *ls_wf_options(void) { cfg_load(); return &CTX_WF; }

LS_COLD bool ls_wf_key(ls_tk_t key, char ch)
{
    if (s_interactive && (key == LS_TK_LEFT || key == LS_TK_RIGHT)) {
        uint32_t at = s_scope.mark ? s_scope.mark : s_dial ? s_dial : s_center;
        int64_t hz = (int64_t)at + (key == LS_TK_LEFT ? -1 : 1) * (int64_t)(s_step ? s_step : 1);
        if (hz > 0 && hz <= UINT32_MAX) s_scope.mark = (uint32_t)hz;
        return true;
    }
    if (key == LS_TK_CHAR && ch == ' ') { act(10); return true; }
    ls_btn_t b[LS_WF_BTNS];
    char v[LS_WF_BTNS][12];
    ls_rf_buttons(b, v);

    if (key == LS_TK_CHAR) {

        const int i = ls_btn_key(ch, b, LS_WF_BTNS);
        if (i >= 0) { act(i); s_focus = i; return true; }
        if (ch == 'm' || ch == 'M') {
            if (s_interactive) {
                s_scope.mark = s_scope.mark ? 0 : scope_pick(s_center, s_width, 1, 0, s_dial, s_step);
                return true;
            }
            s_marker = (s_marker < 0) ? s_plot_rect.w / 2 : -1;
            return true;
        }
        /* B puts the button strip away and brings it back. Not on
           the strip itself as an eleventh button - a control whose only
           route back is the thing it hides is a trap - and landscape only,
           because portrait has no keyboard to press it with. */
        if ((ch == 'b' || ch == 'B') && ls_tui_is_wide()) {
            /* No invalidate needed: the frame is blanked before every
               draw, so the cells the bar occupied are redrawn as spectrum
               and the diff carries them. */
            s_bar_hidden = !s_bar_hidden;
            return true;
        }
        return false;
    }
    switch (key) {
    case LS_TK_LEFT:
        if (s_marker < 0) s_marker = s_plot_rect.w / 2;
        else if (s_marker > 0) s_marker--;
        return true;
    case LS_TK_RIGHT:
        if (s_marker < 0) s_marker = s_plot_rect.w / 2;
        else if (s_marker < s_plot_rect.w - 1) s_marker++;
        return true;
    case LS_TK_UP:    s_cfg.ref = (int8_t)(s_cfg.ref < 8 ? s_cfg.ref + 1 : 8); cfg_save(); return true;
    case LS_TK_DOWN:  s_cfg.ref = (int8_t)(s_cfg.ref > -8 ? s_cfg.ref - 1 : -8); cfg_save(); return true;
    case LS_TK_ENTER: s_cfg.paused = !s_cfg.paused; cfg_save(); return true;
    case LS_TK_ESC:   return false;
    default: return false;
    }
}

/* A square face: the keys used while watching, a thumb high. Every key is on
   the bottom sheet. */
/* The tall panel has the same four and DISPLAY, which opens the rest of the
   list as OPTIONS rows; -1 is that one. */
#define THUMBS 5
static const int8_t THUMB_ACT[THUMBS] = { 11, 7, 3, 10, -1 };   /* ZOOM HOLD COLOR TUNE DISPLAY */
static tui_rect s_thumb[THUMBS];
static tui_rect s_setting[LS_WF_BTNS];
static uint8_t s_overflow[LS_WF_BTNS];
static bool s_falls_face, s_hit_plot;
static int s_overflow_n;

void ls_wf_clear_hits(void)
{
    memset(s_setting,0,sizeof(s_setting));
    memset(s_thumb,0,sizeof(s_thumb));
    s_falls_face=s_hit_plot=false;
    s_overflow_n=0;
    s_bar_rect.h=0;
    s_arrow.h=0;
}
/* Give the most-used controls the first row. On square glass BAND takes
   COLOR's place in the app row, so fit COLOR beside the other settings. */
static const uint8_t FALLS_ORDER[] = { 11, 7, 3, 8, 5, 10, 0, 9, 1, 2, 4, 6 };
static const uint8_t FALLS_HUE[] = {
    TUI_CYAN, TUI_YELLOW, TUI_YELLOW, TUI_MAGENTA, TUI_GREEN, TUI_GREEN,
    TUI_RED, TUI_RED, TUI_MAGENTA, TUI_YELLOW, TUI_YELLOW, TUI_CYAN,
};

static void falls_keys(tui_surface *sf, tui_rect bar, ls_btn_t *b, const char *face_keys)
{
    ls_btn_t overflow[LS_WF_BTNS];
    uint8_t shown[LS_WF_BTNS];
    int n = 0, extra = 0;
    b[10].label = "TUNE";
    if (!face_keys && bar.w>=48 && bar.w<54) {
        /* The reading above keeps full precision. Round the short
           preview to fit a six-column portrait row. */
        static char preview[12];
        const uint32_t hz=ls_wf_marker_hz();
        if (hz) snprintf(preview,sizeof(preview),"%.*f",hz>=1000000000 ? 1 : hz>=100000000 ? 2 : 3,hz/1e6);
        else strcpy(preview,"mark");
        b[10].value=preview;
    }
    b[1].key = 'u';  /* FALLS uses I for IDENTIFY. */
    const bool band_on_face = face_keys && strchr(face_keys, 'n');
    const int face_limit = bar.w < 40 ? 3 : (band_on_face ? 5 : 4);
    for (int i = 0; i < LS_WF_BTNS; i++) {
        const int a = FALLS_ORDER[i];
        if (face_keys && strchr(face_keys, b[a].key)) continue;
        if (face_keys && n == face_limit) {
            s_overflow[extra] = a;
            overflow[extra++] = b[a];
        } else shown[n++] = a;
    }
    s_overflow_n=extra;
    if (extra) {
        ls_btn_bar_raised_slot(sf, tui_rect_make(bar.x, bar.y, bar.w, 0),
                               overflow, extra, -1, LS_BTN_SLOT_WATERFALL);
    }

    const int per_row = face_keys ? n : LS_WF_BTNS / (bar.h / 4);
    if (per_row == 4 && !face_keys) {
        /* TUNE needs eight columns for GHz-range MHz readouts. */
        const uint8_t contrast = shown[7];
        shown[7] = shown[5];
        shown[5] = contrast;
    }
    for (int i = 0; i < n; i++) {
        const int a = shown[i], y = bar.y + (i / per_row) * 4, k = i % per_row;
        const tui_rect box = ls_key_slot(tui_rect_make(bar.x,y,bar.w,4),per_row,k);
        const uint8_t hue = b[a].dim ? TUI_BLUE : FALLS_HUE[a];
        s_setting[a] = box;
        ls_key_paint(sf,box,ls_tr(b[a].label),ls_tr(b[a].value),hue,b[a].on,"direct",ls_key_split(bar.w,per_row,k));
    }
}

bool ls_wf_touch(int col, int row)
{
    if (s_hit_plot && s_interactive && scope_return(&s_scope,s_arrow,col,row)) return true;
    if (s_falls_face) {
        for (int i = 0; i < LS_WF_BTNS; i++) {
            if (!tui_rect_contains(s_setting[i], col, row)) continue;
            if (i != 10 || (s_tuner && ls_wf_marker_hz())) act(i);
            return true;
        }
        if (s_overflow_n && row >= LS_DECK_ROW) {
            const int i = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
            if (i < 0 || i >= s_overflow_n || !ls_btn_enabled(LS_BTN_SLOT_WATERFALL,i)) return false;
            act(s_overflow[i]);
            return true;
        }
    }
    for (int i = 0; i < THUMBS; i++)
        if (s_thumb[i].h > 0 && tui_rect_contains(s_thumb[i], col, row)) {
            if (THUMB_ACT[i] < 0) ls_opt_open(ls_wf_options());
            else if (THUMB_ACT[i] != 10 || (s_tuner && ls_wf_marker_hz())) act(THUMB_ACT[i]);
            return true;
        }
    if (tui_rect_contains(s_bar_rect,col,row)) {
        const int i = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
        if (i >= 0 && i < LS_WF_BTNS && ls_btn_enabled(LS_BTN_SLOT_WATERFALL,i)) { act(i); s_focus = i; return true; }
        return true;
    }

    if (s_hit_plot && tui_rect_contains(s_plot_rect,col,row)) {
        const int c = col - s_plot_rect.x;
        if (s_interactive) {
            if (s_width) s_scope.mark = scope_pick(s_center, s_width, s_plot_rect.w, c, s_dial, s_step);
            s_bar_hidden = false;
            s_tune_note_until = 0;
            return true;
        }
        s_marker = (s_marker == c) ? -1 : c;
        if (s_marker >= 0 || s_falls_face) s_bar_hidden = false;
        return true;
    }
    return false;
}

/* --------------------------------------------------------------- assembling */

/* THE HISTORY IN PANEL PIXELS.

   The cell history above is the data; this draws it through the shared pixel
   renderer: one bin to a pixel across (the panel has more pixels than the
   widest source has bins), newest row at the top, a few pixel rows to each
   history row so the picture still moves at a readable pace. Each row is
   coded through the window it was written under, and ref and range ride in
   the colour table, so CONTRAST redraws the whole history as the cells did.

   Rows are copied in on the UI task at draw time; ls_wf_push can run on a
   radio task and never touches the pixels. The panel moves what it shows by
   the new rows only (ls_tui_image_ring). Composition costs a few rows;
   presenting a scrolling image still copies the retained framebuffer band. */
static EXT_RAM_BSS_ATTR ls_pwf_t s_pix;
/* Called at display initialization, outside app switching. Portrait and
   landscape share the same pixel budget and the larger axis capacity. */
void ls_wf_prepare(int width, int height)
{
    if (width <= 0 || height <= 0) return;
    const int axis = width > height ? width : height;
    ensure_hist();
    ls_pwf_reserve(&s_pix, (size_t)width * height,
                   (size_t)axis * LS_WF_BINS_MAX, (size_t)axis);
}

int ls_wf_plot_px(void)
{
    return s_pix.img && (s_cfg.grain == LS_WF_GRAIN_PIXEL || s_cfg.grain == LS_WF_GRAIN_SMOOTH) ? s_pix.w : 0;
}

static uint32_t s_pix_pushes;
static uint32_t s_pix_seen, s_pix_updates, s_pix_lines;
static ls_wf_owner_t s_pix_owner;
static int s_pix_bins = -1;
static uint8_t s_pix_zoom;
static bool s_pix_smooth;

static inline bool smooth_on(void) { return s_cfg.grain == LS_WF_GRAIN_SMOOTH; }

/* Pixel rows per history row: a band sweep is a row every second or more
   and gets a thick one, a fast FFT feed thin ones, and never so thin that the
   rows the history holds would leave the picture part empty. */
static int pix_rows_base(void)
{
    return s_have_feed && s_feed.period_ms >= 1000 ? 8 : s_st.row_ms && s_st.row_ms < 120 ? 2 : 4;
}
static int s_time_height;
static int pix_rows_per_row(void)
{
    const int k = pix_rows_base();
    const int fill = (s_time_height + LS_WF_ROWS_MAX - 1) / LS_WF_ROWS_MAX;
    return k > fill ? k : fill;
}

/* SMOOTH's colour maps: the cell palettes' hues as continuous ramps, so a
   signal fades up out of the floor instead of stepping through sixteen
   theme colours. Dark ground first; Daylight runs from the page's own
   ground to dark ink, as the cell palettes do. */
static const ls_pwf_stop_t SMOOTH_DARK[LS_WF_PAL__COUNT][8] = {
    [LS_WF_PAL_HEAT] = {{0, 0, 0, 0}, {40, 8, 10, 90}, {80, 10, 70, 210}, {120, 0, 175, 225},
                        {155, 60, 215, 90}, {195, 245, 225, 40}, {230, 250, 70, 30}, {255, 255, 250, 245}},
    [LS_WF_PAL_ICE] = {{0, 0, 0, 0}, {50, 4, 16, 70}, {100, 14, 70, 190}, {150, 30, 150, 240},
                       {195, 90, 215, 255}, {230, 185, 240, 255}, {255, 250, 255, 255}, {255, 250, 255, 255}},
    [LS_WF_PAL_PHOSPHOR] = {{0, 0, 0, 0}, {50, 0, 35, 8}, {105, 0, 105, 25}, {160, 30, 200, 55},
                            {210, 140, 255, 130}, {255, 235, 255, 230}, {255, 235, 255, 230}, {255, 235, 255, 230}},
    [LS_WF_PAL_NEON] = {{0, 0, 0, 0}, {45, 50, 0, 70}, {95, 170, 0, 180}, {145, 90, 70, 255},
                        {190, 0, 215, 255}, {225, 190, 255, 110}, {255, 255, 255, 230}, {255, 255, 255, 230}},
};
static const ls_pwf_stop_t SMOOTH_DAY[LS_WF_PAL__COUNT][6] = {
    [LS_WF_PAL_HEAT] = {{0, 0, 0, 0}, {60, 150, 170, 230}, {120, 30, 80, 200}, {175, 0, 30, 140},
                        {220, 200, 30, 30}, {255, 100, 0, 0}},
    [LS_WF_PAL_ICE] = {{0, 0, 0, 0}, {70, 160, 200, 240}, {140, 50, 110, 210}, {200, 10, 50, 160},
                       {255, 0, 10, 80}, {255, 0, 10, 80}},
    [LS_WF_PAL_PHOSPHOR] = {{0, 0, 0, 0}, {70, 150, 215, 150}, {140, 40, 150, 60}, {200, 0, 90, 20},
                            {255, 0, 40, 0}, {255, 0, 40, 0}},
    [LS_WF_PAL_NEON] = {{0, 0, 0, 0}, {70, 220, 160, 230}, {140, 170, 40, 190}, {200, 100, 0, 140},
                        {255, 40, 0, 70}, {255, 40, 0, 70}},
};

/* Where a colour of the smooth palettes stands in the window, which begins at
   the middle of the noise and is 36 dB high: the noise just over black, 6 dB
   more a clear blue, 20 dB more past the greens. A feed that measured its
   noise keeps 3 dB of ups and downs dark too. Straight along the window, 6 dB were a dark blue nobody saw. */
static uint8_t colour_at(int at)
{
    static const uint8_t pal[] = {0, 8, 28, 80, 120, 176, 255}, even[] = {0, 8, 31, 45, 84, 145, 255}, known[] = {0, 22, 40, 48, 84, 145, 255};
    const uint8_t *win = s_have_feed && s_feed.scaled ? known : even;
    int i = 1;
    while (i < 6 && at > pal[i]) i++;
    return (uint8_t)(win[i - 1] + (at - pal[i - 1]) * (win[i] - win[i - 1]) / (pal[i] - pal[i - 1]));
}

LS_COLD static void pix_colours(void)
{
    const ls_tui_theme_t *th = ls_tui_active_theme();
    if (smooth_on()) {
        const int pal = s_cfg.palette < LS_WF_PAL__COUNT ? s_cfg.palette : 0;
        ls_pwf_stop_t stops[8];
        const int n = s_light ? 6 : 8;
        memcpy(stops, s_light ? SMOOTH_DAY[pal] : SMOOTH_DARK[pal], (size_t)n * sizeof(*stops));
        /* The floor is the screen's own ground, whatever the theme. */
        const uint16_t g = th->palette[TUI_BLACK];
        stops[0] = (ls_pwf_stop_t){0, (uint8_t)((g >> 11) * 255 / 31),
                                   (uint8_t)(((g >> 5) & 63) * 255 / 63), (uint8_t)((g & 31) * 255 / 31)};
        for (int i = 0; i < n; i++) stops[i].at = colour_at(stops[i].at);
        const int span = s_cfg.range ? s_cfg.range : 16;
        const float lo = 17.0f * s_cfg.ref, hi = 17.0f * (s_cfg.ref + 15.0f * span / 16.0f);
        ls_pwf_colours(&s_pix, stops, n, lo, hi);
        return;
    }
    ls_pwf_stop_t stops[16];
    for (int l = 0; l < 16; l++) {
        /* Levels 0 and 1 are the floor's floor, drawn as nothing; the first
           colour is whole 6 dB over the noise, so its ups and downs stay dim. */
        const uint16_t c = th->palette[level_colour(s_cfg.palette, l < 2 ? 0 : l, s_light) & 15];
        stops[l] = (ls_pwf_stop_t){(uint8_t)(l < 2 ? l * 20 : 50 + (l - 2) * 205 / 13), (uint8_t)((c >> 11) * 255 / 31),
                                   (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31)};
    }
    /* level = (code / 17 - ref) * 16 / range, as level_between has it. */
    const int span = s_cfg.range ? s_cfg.range : 16;
    const float lo = 17.0f * s_cfg.ref, hi = 17.0f * (s_cfg.ref + 15.0f * span / 16.0f);
    ls_pwf_colours(&s_pix, stops, 16, lo, hi);
}

int ls_wf_smooth_stops(int palette, ls_pwf_stop_t out[8])
{
    if (palette < 0 || palette >= LS_WF_PAL__COUNT) palette = 0;
    memcpy(out, SMOOTH_DARK[palette], sizeof(SMOOTH_DARK[palette]));
    const uint16_t g = ls_tui_active_theme()->palette[TUI_BLACK];
    out[0] = (ls_pwf_stop_t){0, (uint8_t)((g >> 11) * 255 / 31),
                             (uint8_t)(((g >> 5) & 63) * 255 / 63), (uint8_t)((g & 31) * 255 / 31)};
    return 8;
}

/* The rows accepted since the last draw, oldest first. */
static void pix_sync(bool fresh)
{
    if (fresh || s_owner != s_pix_owner || s_nbins != s_pix_bins ||
        s_zoom != s_pix_zoom || s_st.pushes < s_pix_pushes || s_pix_smooth) {
        ls_pwf_clear(&s_pix);
        int first, count;
        visible_bins(&first, &count);
        ls_pwf_axis_even(&s_pix, first, first + count - 1);
        s_pix_owner = s_owner;
        s_pix_bins = s_nbins;
        s_pix_zoom = s_zoom;
        s_pix_smooth = false;
        /* Start from what the history already holds. */
        s_pix_pushes = s_st.pushes > (uint32_t)s_filled ? s_st.pushes - (uint32_t)s_filled : 0;
    }
    uint32_t n = s_st.pushes - s_pix_pushes;
    if (n > (uint32_t)s_filled) n = (uint32_t)s_filled;
    const int k = pix_rows_per_row();
    for (int back = (int)n - 1; back >= 0; back--) {
        const int idx = (s_head - back + LS_WF_ROWS_MAX * 2) % LS_WF_ROWS_MAX;
        int lo = s_row_lo[idx], hi = s_row_hi[idx];
        if (hi - lo < 8) hi = lo + 8;
        const uint8_t *row = s_hist[idx];
        int delta = row_delta(idx);
        uint8_t *first = ls_pwf_push(&s_pix);
        if (!first) break;
        for (int i = 0; i < s_nbins && i < LS_WF_BINS_MAX; i++) {
            int b=i+delta;
            if (b<0 || b>=s_nbins) { first[i]=0; continue; }
            int c = ((int)row[b] - lo) * 255 / (hi - lo);
            first[i] = s_row_gap[idx] && i < 8 ? ((i & 1) ? 0 : 255) :
                       (uint8_t)(c < 1 ? 1 : c > 255 ? 255 : c);
        }
        for (int r = 1; r < k; r++) {
            uint8_t *line = ls_pwf_push(&s_pix);
            if (line) memcpy(line, first, LS_WF_BINS_MAX);
            first = line ? line : first;
        }
    }
    s_pix_pushes = s_st.pushes;
}

/* SMOOTH: THE SAME ROWS, MOVING AT A STEADY PACE.

   PIXEL drops each row in as k identical pixel lines the moment it lands,
   so the picture stands still and then jumps k pixels at the row rate. Here
   the k lines between two rows are emitted as time passes, paced by the
   measured row interval, and the first half of them go from row n-1 to row
   n; the rest are row n as measured, so a burst keeps its edges. The scroll
   moves a pixel or two every frame instead of k pixels a row. It costs one
   row of delay: the lines of row n start when row n has arrived. When rows
   stop the picture stops on the last one. */
static uint32_t s_sm_row;        /* push number of the row being blended to  */
static int      s_sm_done;       /* lines emitted toward it, 0..k            */
static int64_t  s_sm_t0;         /* when it arrived (as far as pacing knows) */
static bool     s_sm_gap;
static EXT_RAM_BSS_ATTR uint8_t s_sm_prev[LS_WF_BINS_MAX], s_sm_next[LS_WF_BINS_MAX];
LS_PLAIN_STATIC(s_sm_prev);
LS_PLAIN_STATIC(s_sm_next);

/* Row `push` (1 = the first since the claim) as colour codes through the
   window it was written under; false when the history no longer holds it. */
static bool sm_codes(uint32_t push, uint8_t *out, bool *gap)
{
    const uint32_t back = s_st.pushes - push;
    if (push == 0 || back >= (uint32_t)s_filled) return false;
    const int idx = (s_head - (int)back + LS_WF_ROWS_MAX * 2) % LS_WF_ROWS_MAX;
    int lo = s_row_lo[idx], hi = s_row_hi[idx];
    if (hi - lo < 8) hi = lo + 8;
    const uint8_t *row = s_hist[idx];
    int delta = row_delta(idx);
    for (int i = 0; i < s_nbins && i < LS_WF_BINS_MAX; i++) {
        int b=i+delta;
        if (b<0 || b>=s_nbins) { out[i]=0; continue; }
        const int c = ((int)row[b] - lo) * 255 / (hi - lo);
        out[i] = (uint8_t)(c < 1 ? 1 : c > 255 ? 255 : c);
    }
    *gap = s_row_gap[idx];
    return true;
}

/* Line j of k toward s_sm_next. */
static void sm_emit(int j, int k)
{
    uint8_t *line = ls_pwf_push(&s_pix);
    if (!line) return;
    const int n = s_nbins < LS_WF_BINS_MAX ? s_nbins : LS_WF_BINS_MAX;
    if (2 * j >= k) memcpy(line, s_sm_next, (size_t)n);
    else
        for (int i = 0; i < n; i++)
            line[i] = (uint8_t)(s_sm_prev[i] + ((int)s_sm_next[i] - s_sm_prev[i]) * 2 * j / k);
    if (s_sm_gap)
        for (int i = 0; i < 8 && i < n; i++) line[i] = (i & 1) ? 0 : 255;
}

/* Make row `push` the one being blended to, the current one its start. */
static bool sm_advance(uint32_t push)
{
    bool gap = false;
    memcpy(s_sm_prev, s_sm_next, sizeof(s_sm_prev));
    if (!sm_codes(push, s_sm_next, &gap)) return false;
    s_sm_row = push;
    s_sm_done = 0;
    s_sm_gap = gap;
    return true;
}

static void pix_sync_smooth(bool fresh, int64_t now)
{
    const int k = pix_rows_per_row();
    if (fresh || !s_pix_smooth || s_owner != s_pix_owner || s_nbins != s_pix_bins ||
        s_zoom != s_pix_zoom || s_st.pushes < s_sm_row) {
        ls_pwf_clear(&s_pix);
        int first, count;
        visible_bins(&first, &count);
        ls_pwf_axis_even(&s_pix, first, first + count - 1);
        s_pix_owner = s_owner;
        s_pix_bins = s_nbins;
        s_pix_zoom = s_zoom;
        s_pix_smooth = true;
        /* What the history holds goes in at once, blended the same way, so
           an opened picture is full and continuous from its first frame. */
        const uint32_t oldest = s_st.pushes - (uint32_t)s_filled + 1;
        bool gap = false;
        s_sm_row = 0;
        if (s_filled > 0 && sm_codes(oldest, s_sm_next, &gap)) {
            s_sm_row = oldest;
            s_sm_gap = gap;
            sm_emit(k, k);
            for (uint32_t p = oldest + 1; p <= s_st.pushes; p++) {
                if (!sm_advance(p)) break;
                for (int j = 1; j <= k; j++) sm_emit(j, k);
            }
        }
        s_sm_done = k;
        s_sm_t0 = now;
        /* PIXEL's own sync starts over from here if it is chosen again. */
        s_pix_pushes = s_st.pushes;
        return;
    }
    if (!s_sm_row) {                        /* rows began after the reset */
        if (!s_st.pushes) return;
        bool gap = false;
        if (!sm_codes(s_st.pushes, s_sm_next, &gap)) return;
        memcpy(s_sm_prev, s_sm_next, sizeof(s_sm_prev));
        s_sm_row = s_st.pushes;
        s_sm_gap = gap;
        sm_emit(k, k);
        s_sm_done = k;
        s_sm_t0 = now;
        return;
    }
    /* Rows that landed since: finish the blend under way, and any row the
       history skipped past is drawn whole on the way to the newest. */
    while (s_sm_row < s_st.pushes) {
        while (s_sm_done < k) sm_emit(++s_sm_done, k);
        uint32_t next = s_sm_row + 1;
        const uint32_t oldest = s_st.pushes - (uint32_t)s_filled + 1;
        if (next < oldest) next = oldest;
        if (!sm_advance(next)) break;
        s_sm_t0 = now;
    }
    /* The blend toward the newest row, spread over one row interval.
       Rounded, not floored: with two lines a row and two frames a row,
       flooring put both lines on the second frame and the picture moved
       every other frame. */
    const int64_t period_us = (int64_t)(s_st.row_ms ? s_st.row_ms : 100) * 1000;
    int due = (int)(((now - s_sm_t0) * k + period_us / 2) / period_us);
    if (due > k) due = k;
    while (s_sm_done < due) sm_emit(++s_sm_done, k);
}

/* The history in pixels, or false to draw it in cells: a cell look chosen,
   no PSRAM, or the panel's image cells taken by another picture. */
static bool draw_pixels(tui_surface *sf, tui_rect r)
{
    if ((s_cfg.grain != LS_WF_GRAIN_PIXEL && !smooth_on()) || !s_hist || r.w < 4 || r.h < 2 ||
        !ls_tui_has_images()) return false;
    const uint16_t *src = NULL;
    if (ls_tui_image_now(NULL, &src, NULL, NULL, NULL) && src && src != s_pix.img) return false;
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0) return false;
    /* A failed boot reservation uses cells; never retry a large allocation
       from a decoder's first frame. Rotation also fits the reserved budget. */
    if (s_pix.pixel_capacity < (size_t)r.w * cw * r.h * ch ||
        s_pix.hist_capacity < (size_t)r.h * ch * LS_WF_BINS_MAX ||
        s_pix.axis_capacity < (size_t)r.w * cw) return false;
    static uint32_t axis, span;
    const bool same = (!s_feed.live || (axis == s_feed.center_hz && span == s_feed.span_hz)) &&
                      s_pix.img && s_pix.w == r.w * cw;
    /* Resize only the RGB window. Keep time, blend phase and the codes
       behind the tray in the history allocation made at boot. */
    int height=r.h*ch;
    if (same && s_pix.h!=height) {
        s_pix.h=height;
        s_pix.pos=0;
        s_pix.redraw=true;
    } else if (!ls_pwf_size(&s_pix,LS_PWF_DOWN,r.w*cw,height,LS_WF_BINS_MAX)) return false;
    s_pix.lines=(int)(s_pix.hist_capacity/LS_WF_BINS_MAX);
    if (!same || height>s_time_height) s_time_height=height;
    axis = s_feed.center_hz;
    span = s_feed.span_hz;
    pix_colours();
    /* Reserve code zero for an uncovered bin. A measured bin below
       the colour scale still has a visible floor on a dark display. */
    if (s_feed.live && !s_light) {
        s_pix.lut[0]=0;
        for (int i=1;i<256;i++) if (!s_pix.lut[i]) s_pix.lut[i]=0x0023;
    }
    const int64_t now = esp_timer_get_time();
    if (smooth_on()) pix_sync_smooth(!same, now);
    else             pix_sync(!same);
    const uint16_t white = ls_tui_active_theme()->palette[TUI_WHITE | TUI_BRIGHT];
    /* Only remap the axis on a drag. The ring and its time base stay intact. */
    static int last_shift;
    if (last_shift != s_shift || s_pix.redraw) {
        int first, count;
        visible_bins(&first, &count);
        ls_pwf_axis_even(&s_pix, first, first + count - 1);
        if (s_shift) {
            for (int i = 0; i < s_pix.freq_px; i++) {
                if (first + i * count / s_pix.freq_px >= s_nbins || s_pix.first[i] < 0 || s_pix.first[i] >= s_nbins)
                    s_pix.first[i] = -1;
                else if (s_pix.last[i] >= s_nbins)
                    s_pix.last[i] = s_nbins - 1;
            }
        }
        last_shift = s_shift;
    }
    if (s_interactive) {
        scope_pixels(&s_pix, scope_col(s_dial, s_center, s_width, s_pix.w),
                     scope_col(s_scope.mark, s_center, s_width, s_pix.w));
    } else {
        if (s_pix.dial1) { s_pix.dial1 = 0; s_pix.redraw = true; }
        ls_pwf_mark(&s_pix, marker_px(s_pix.w, cw), white);
    }
    /* SMOOTH moves every frame by what is due; PIXEL coalesces. */
    ls_pwf_compose(&s_pix, now, smooth_on() ? 0 : s_have_feed && s_feed.iq ? 100000 : 33000);
    if (s_pix.serial != s_pix_seen) {
        s_pix_seen = s_pix.serial;
        s_pix_updates++;
        s_pix_lines += s_pix.freq_px ? s_pix.stat_px / (uint32_t)s_pix.freq_px : 0;
    }
    ls_pwf_show(&s_pix, sf, r);
    /* A panel that does not keep the picture (a bench without one) gets
       the cells instead, on a cleared rectangle. */
    if (!ls_tui_image_now(NULL, &src, NULL, NULL, NULL) || src != s_pix.img) {
        tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        return false;
    }
    return true;
}

/* How far a colour stands off the ground, 0..255, by its widest channel. */
static int off_ground(uint16_t c, uint16_t g)
{
    const int r = abs((c >> 11) - (g >> 11)) * 8, b = abs((c & 31) - (g & 31)) * 8;
    const int gr = abs((c >> 5 & 63) - (g >> 5 & 63)) * 4;
    return r > gr ? (r > b ? r : b) : gr > b ? gr : b;
}

static int trace_row(int v, int lo, int hi, int h)
{
    const int y = h - 2 - (v - lo) * (h - 2) / (hi - lo);
    return y < 0 ? 0 : y > h - 2 ? h - 2 : y;
}

/* One column of a line: half way to each neighbour, `thick` pixels under it. */
static void trace_join(int before, int here, int next, int h, int thick, int16_t *top, int16_t *end)
{
    int a = here, b = here;
    if (here < h) {
        const int l = before < h ? (here + before) / 2 : here, r = next < h ? (here + next) / 2 : here;
        a = l < a ? l : a; a = r < a ? r : a;
        b = l > b ? l : b; b = (r > b ? r : b) + thick;
    }
    *top = (int16_t)a;
    *end = (int16_t)(b > h ? h : b);
}

#ifndef ESP_PLATFORM
static const ls_tui_plot_t *s_plot_drawn;      /* the trace of the last draw, for ls_wf_probe */
#endif
/* The spectrum in pixels, column for column the picture below it: a pixel
   shows the strongest of the same bins, at its full height, in the colour the
   waterfall gives that level. The cells keep the old bars for a reader that
   has no pixels. False to draw those bars instead. */
static bool draw_trace(tui_surface *sf, tui_rect r)
{
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if ((s_cfg.grain != LS_WF_GRAIN_PIXEL && !smooth_on()) || r.w < 4 || r.h < 2 || cw <= 0 || ch <= 0 ||
        !s_hist || !s_pix.img || !ls_tui_has_images() || !s_nbins) return false;
    const int w = r.w * cw, h = r.h * ch;
    ls_tui_plot_t *p = ls_tui_plot(r, w, h);
    if (!p) return false;
#ifndef ESP_PLATFORM
    s_plot_drawn = p;
#endif
    ls_ink_keep(r);
    pix_colours();

    const int lo = s_axis_lo, hi = s_auto_top > lo + 16 ? s_auto_top : lo + 16;
    const int dark = s_auto_lo, full = s_auto_hi > dark + 8 ? s_auto_hi : dark + 8;
    const uint16_t *pal = ls_tui_active_theme()->palette, ground = pal[TUI_BLACK];
    static EXT_RAM_BSS_ATTR uint16_t lut[256];
    static EXT_RAM_BSS_ATTR int16_t row_of[256];        /* trace_row of every level */
    static int key[5];
    const int now[5] = { h, lo, hi, dark, full };
    if (memcmp(key, now, sizeof(key)) || p->ground != ground || memcmp(lut + 1, s_pix.lut + 1, 255 * sizeof(*lut))) {
        memcpy(key, now, sizeof(key));
        memcpy(lut, s_pix.lut, sizeof(lut));
        for (int v = 0; v < 256; v++) row_of[v] = (int16_t)trace_row(v, lo, hi, h);
        /* The line has to be seen on the ground even at the noise. */
        int least = 1;
        while (least < 160 && off_ground(lut[least], ground) < 120) least++;
        for (int y = 0; y < h; y++) {
            const int raw = lo + (h - 1 - y) * (hi - lo) / (h - 1);
            int c = (raw - dark) * 255 / (full - dark);
            c = c < 0 ? 0 : c > 255 ? 255 : c;
            p->line[y] = lut[least + c * (255 - least) / 255];
            p->fill[y] = blend565(p->line[y], ground, 72);
        }
        p->repaint = true;
    }
    p->ground = ground;
    p->grid = blend565(pal[TUI_CYAN], ground, 110);
    p->peak = blend565(pal[TUI_WHITE | TUI_BRIGHT], ground, 150);

    int first, count;
    visible_bins(&first, &count);
    const uint8_t *row = s_have_preview ? s_preview : s_filled > 0 ? s_hist[s_head] : NULL;
    struct { int before, here; } line = { h, h }, held = { h, h };
    int edge = first, over = 0;         /* ls_pwf_even, a step at a time: no divisions */
    const int step = count / w, rest = count % w;
    for (int x = -1; x < w; x++) {
        /* The rows of column x+1, h where nothing was measured. */
        int next = line.here, next_held = held.here, a, b;
        if (x + 1 < w) {
            next = next_held = h;
            a = edge;
            edge += step;
            if ((over += rest) >= w) { over -= w; edge++; }
            b = edge > a ? edge - 1 : a;
            if (row && a >= 0 && a < s_nbins) {
                int v = 0, top = 0;
                for (; a <= b && a < s_nbins; a++) {
                    if (row[a] > v) v = row[a];
                    if (s_peak[a] > top) top = s_peak[a];
                }
                next = row_of[v];
                if (s_cfg.peak_hold) next_held = row_of[top];
            }
        }
        if (x < 0) { line.before = line.here = next; held.before = held.here = next_held; continue; }
        ls_tui_plot_col_t *c = &p->col[x];
        trace_join(line.before, line.here, next, h, 2, &c->top, &c->end);
        trace_join(held.before, held.here, next_held, h, 1, &c->peak, &c->under);
        line.before = line.here; line.here = next;
        held.before = held.here; held.here = next_held;
    }

    if (s_interactive) {
        p->dial = (int16_t)scope_col(s_dial, s_center, s_width, w);
        p->mark = (int16_t)scope_col(s_scope.mark, s_center, s_width, w);
        p->slim = false;
        p->mark_colour = 0xfe00;
    } else {
        p->dial = -1;
        p->mark = (int16_t)marker_px(w, cw);
        p->slim = true;
        p->mark_colour = pal[TUI_WHITE | TUI_BRIGHT];
    }

    spectrum_cells(sf, r);
    spectrum_marks(sf, r);
    for (int y = r.y; y < r.y + r.h && y < sf->h; y++)
        for (int x = r.x; x < r.x + r.w && x < sf->w; x++)
            if (x >= 0 && y >= 0) sf->back[y * sf->w + x].face = TUI_PLOT;
    int16_t rows[3];
    int x0 = 0, x1 = 0;
    const int n = draw_power_axis(sf, r, rows, &x0, &x1);
    for (int i = 0; i < 4; i++) p->grid_y[i] = -1;
    for (int i = 0; i < n; i++) {
        p->grid_y[i] = (int16_t)(rows[i] * ch + ch / 2);
        for (int x = r.x + x0; x < r.x + x1; x++) {
            const int y = r.y + rows[i];
            if (x < 0 || y < 0 || x >= sf->w || y >= sf->h) continue;
            tui_cell *c = &sf->back[y * sf->w + x];
            if (!c->face && c->ch != ' ') c->face = TUI_PLOT_TEXT;
            else if (!c->face) c->face = TUI_PLOT;
        }
    }
    return true;
}

/* How many of `room` rows the picture's history covers. Four cell rows at a
   time: each step lays the picture out afresh. */
static int pix_rows_ready(int room)
{
    int ch = 0;
    ls_tui_geometry(NULL, NULL, NULL, &ch);
    if (ch <= 0 || s_filled >= LS_WF_ROWS_MAX) return room;
    const int have = s_filled * pix_rows_base() / ch;
    return have >= room ? room : have < 8 ? (room < 4 ? room : 4) : have / 4 * 4;
}

static void layout_and_draw(tui_surface *sf, tui_rect area, bool chrome,
                            bool falls_face, const char *face_keys, const ls_wf_header_t *header)
{
    const int64_t t0 = esp_timer_get_time();
    /* Once per draw; every level below is coloured against it. */
    s_light = ls_tui_daylight();
    s_interactive = s_requested;
    s_requested = false;
    s_shift = 0;
    if (s_interactive && s_have_feed && s_feed.span_hz && s_nbins) {
        visible_band(&s_center, &s_width);
        if (!s_dial && s_feed.mark_hz) s_dial = s_feed.mark_hz;
        else if (!s_dial && s_feed.iq)
            s_dial = s_scope.ready && s_scope.offset ? s_scope.dial : s_feed.center_hz;
        tui_rect hit = s_plot_rect;
        if (hit.y + hit.h > s_bottom) hit.h = s_bottom - hit.y;
        const bool live=s_feed.live && ls_wf_source_pan && s_dial;
        int zoom = scope_follow(&s_scope,hit,s_dial,s_width, live ? 1766000000 :
                     (int)(s_feed.span_hz-s_width)/2);
        if (zoom > 0 && s_zoom < (s_real_zoom || (s_zoom == 1 && s_zoomer) ? 32 : 4))
            zoom_to(s_zoom * 2);
        if (zoom < 0 && s_zoom > 1) zoom_to(s_zoom / 2);
        s_native_span = s_feed.span_hz * (s_real_zoom ? s_zoom : 1);
        static bool tracking;
        if (live && s_real_zoom && s_scope.offset && s_zoomer) {
            if (!tracking) tracking=s_zoomer(s_owner,s_zoom,0);
        } else tracking=false;
        if (!live || !ls_wf_source_pan(s_owner,s_dial,s_scope.offset,s_scope.dragging)) {
            int limit=(s_nbins-s_nbins/(s_real_zoom ? 1 : s_zoom))/2;
            s_shift = (int)ls_wf_steps((int64_t)s_scope.offset*s_nbins,s_feed.span_hz);
            if (s_shift>limit) s_shift=limit;
            if (s_shift< -limit) s_shift= -limit;
        }
        visible_band(&s_center, &s_width);
    } else if (s_interactive) s_width = 0;

    ls_wf_clear_hits();
    s_header_hz = 0;
    if (!falls_face && (!s_hist || (s_filled == 0 && !s_have_preview))) {
        const uint8_t dim = LS_ATTR_DIM;
        tui_put_str(sf, area, area.x + 2, area.y + 1,
                    s_cfg.paused ? "HELD" :
                    s_hist ? "waiting for the receiver"
                           : "no PSRAM for the waterfall", dim);
        if (!chrome) return;
    }

    tui_rect body = area;
    tui_rect readout = {0};
    const bool heading = chrome && header_dial(header) && area.h >= 3;
    s_falls_face = falls_face;
    /* Landscape can put the buttons away. */

    const bool square = chrome && ls_tui_is_square() && area.h >= 12;
    if (chrome && !square && ls_tui_is_wide() && s_bar_hidden && !s_cfg.paused &&
        (falls_face || !keys_fitted())) {
        chrome = false;
        s_bar_rect = tui_rect_make(0, -1, 0, 0);
        if (!falls_face) {
            tui_put_str(sf, area, area.x + 2, area.y + area.h - 1,
                        ls_tr("Tap the picture for its controls"), LS_ATTR_DIM);
            body.h--;
        }
    }
    if (chrome) {
        const bool wide = ls_tui_is_wide();
        /* Three portrait rows keep the marker control touchable. */
        int bar_h = wide && ls_tui_keyboard_mode() ? 3 : 4;
        /* A desk window: the keys are a group of controls under the scope,
           in an etched box, not a second toolbar. */
        const bool group = ls_tui_compact() && ls_dui_desk() && area.h >= 14;
        if (group) bar_h = 4;
        if (bar_h > area.h / 3 && !group) bar_h = area.h / 3;
        if (bar_h < 1) bar_h = 1;
        const bool tall = !square && !group && !ls_tui_compact();
        if (square || (tall && bar_h < 3)) bar_h = 3;
        if (tall && !ls_tui_keyboard_mode() && area.h>=10) bar_h=4;
        const bool fitted = keys_fitted() && !ls_wf_pending();              /* the picture has the rows */
        if (fitted) bar_h = 0;
        if (falls_face) bar_h = face_keys || area.w >= 108 ? 4 : area.w >= 48 ? 8 : 12;

        s_bar_rect = tui_rect_make(area.x, area.y + area.h - bar_h,
                                   area.w, bar_h);
        const int chrome_y = s_bar_rect.y;
        if (group) s_bar_rect = ls_dui_group(sf, s_bar_rect, "Waterfall");
        body = tui_rect_make(area.x, area.y, area.w, area.h - bar_h - 1);
        if (group && body.h >= 6) {
            /* A desk window: the picture in a sunken frame (its plot already
               keeps the side columns free); a row over it for the top line. */
            ls_dui_edge(sf, tui_rect_make(body.x, body.y, body.w, body.h), true);
            body = tui_rect_make(body.x, body.y + 1, body.w, body.h - 2);
        }

        ls_btn_t b[LS_WF_BTNS];
        char v[LS_WF_BTNS][12];
        ls_rf_buttons(b, v);
        if (heading && ls_wf_marker_hz() == header_dial(header)) v[10][0] = '\0';
        if (falls_face) falls_keys(sf, s_bar_rect, b, face_keys);
        else if (fitted) s_bar_rect = tui_rect_make(0, -1, 0, 0);
        else if (square || tall) {
            static const uint8_t hue[THUMBS] = { TUI_CYAN, TUI_RED, TUI_MAGENTA, TUI_YELLOW, TUI_GREEN };
            const ls_btn_t display = { "DISPLAY", "", 0, false, false };
            const int n = square ? 4 : THUMBS;
            for (int i = 0; i < n; i++) {
                const int a = THUMB_ACT[i];
                const ls_btn_t *k = a < 0 ? &display : &b[a];
                const int x0 = s_bar_rect.x + s_bar_rect.w * i / n, x1 = s_bar_rect.x + s_bar_rect.w * (i + 1) / n;
                char cap[24];
                snprintf(cap, sizeof(cap), "%s %s", a == 10 ? "TUNE" : k->label, a < 0 ? "" : v[a]);
                if (a < 0 || (i && (square || (int)strlen(cap) + 3 > x1 - x0 || k->dim))) snprintf(cap, sizeof(cap), "%s", a == 10 && !square ? "TUNE" : k->label);
                s_thumb[i] = ls_key_slot(s_bar_rect,n,i);
                ls_key_paint(sf,s_thumb[i],cap,NULL,k->dim ? TUI_BLUE : hue[i],k->on,"direct",ls_key_split(s_bar_rect.w,n,i));
            }
            s_bar_rect.h = 0;
            if (square) ls_btn_bar_raised_slot(sf,s_bar_rect,b,LS_WF_BTNS,s_focus,LS_BTN_SLOT_WATERFALL);
        }
        else if(wide) ls_btn_bar_slot(sf,s_bar_rect,b,LS_WF_BTNS,s_focus,LS_BTN_SLOT_WATERFALL);
        else ls_btn_bar_raised_slot(sf,s_bar_rect,b,LS_WF_BTNS,s_focus,LS_BTN_SLOT_WATERFALL);

        if (!falls_face || s_have_feed) {
            /* The tray may cover the controls. Keep the axis with the
               last visible history row, using the same frequency span. */
            int line=chrome_y;
            if (s_interactive && line>s_bottom && s_bottom>=body.y+4) {
                line=s_bottom;
                body.h=line-body.y-1;
            }
            readout = tui_rect_make(area.x+1,line-1,area.w-2,1);
        }
    } else {
        s_bar_rect = tui_rect_make(0, -1, 0, 0);
    }

    if (heading) {
        body.y++;
        body.h--;
    }

    if (body.h < 2 || body.w < 6) {
        s_plot_rect = tui_rect_make(0, 0, 0, 0);
        s_st.draw_us = 0;
        return;
    }

    int spec_h = body.h * s_cfg.split_pct / 100;
    if (s_cfg.split_pct > 0 && spec_h < 2) spec_h = 2;
    if (spec_h > body.h) spec_h = body.h;
    /* Until the history reaches the frequency line the trace has some of the
       rest, half its own height at most: it is drawn in cells, and a slow feed
       fills for over a minute. */
    if (!s_interactive && spec_h > 0 && s_hist && s_filled > 0 && (s_cfg.grain == LS_WF_GRAIN_PIXEL || smooth_on()) && ls_tui_has_images()) {
        const int most = spec_h * 3 / 2, rest = body.h - pix_rows_ready(body.h - spec_h);
        spec_h = rest > most ? most : rest;
    } else if (!s_interactive && spec_h > 0 && s_have_feed && s_feed.period_ms >= 1000) {
        int history_rows = s_filled;
        if (s_cfg.grain == LS_WF_GRAIN_DENSE) history_rows = (history_rows + 1) / 2;
        if (history_rows < body.h - spec_h) spec_h = body.h - history_rows;
    }
    /* The M5 tray leaves thirteen rows below the signal card. Keep
       four for the spectrum and nine for history, even during warmup. */
    const bool glass=ls_tui_is_square() && s_cfg.split_pct && s_cfg.split_pct<100;
    if (glass && body.h>=13 && spec_h<4) spec_h=4;
    int fall_h = body.h - spec_h;
    if (s_interactive && s_bottom < body.y + body.h) {
        /* Crop the oldest rows. A large spectrum split gives up trace
           rows first so even a short history stays visible. */
        const int room = s_bottom - body.y;
        const int keep = glass && room>=13 ? 9 : fall_h >= 8 ? (fall_h + 1) / 2 : 4;
        if (spec_h > room - keep) spec_h = room > keep ? room - keep : 0;
        fall_h = room > spec_h ? room - spec_h : 0;
    }
#ifndef ESP_PLATFORM
    if (s_interactive && getenv("LSSIM_RECEIVER"))
        printf("Waterfall y=%d free=%d limit=%d\n", body.y + spec_h, fall_h, s_bottom);
#endif

    /* An SDK mini view sits directly below the app's own frequency axis.
       Its caller has already reserved the margins and the left rule. */
    s_plot_rect = !chrome && !falls_face && s_owner == LS_WF_OWNER_USER
                ? body : tui_rect_make(body.x + 1, body.y, body.w - 2, spec_h+fall_h);
    s_hit_plot=true;
    if (s_interactive) {
        s_marker = scope_col(ls_wf_marker_hz(), s_center, s_width, s_plot_rect.w);
        s_marker_initial = false;
    }
    /* The same picture in another width, turned or on another page. */
    static int marker_w;
    if (marker_w != s_plot_rect.w) {
        if (s_marker >= 0 && marker_w > 0) {
            if (marker_home()) s_marker_initial = true;
            else s_marker = s_marker * s_plot_rect.w / marker_w;
        }
        marker_w = s_plot_rect.w;
    }
    if (s_marker_initial && (!falls_face || s_have_feed)) {
        s_marker = s_have_feed && s_feed.mark_hz ? col_for_hz(s_feed.mark_hz, s_plot_rect.w)
                                                 : s_plot_rect.w/2;
        s_marker_initial=false;
        s_marker_on_mark = s_have_feed ? s_marker : -1;
        s_marker_on_mark_zoom = s_zoom;
    }
    if (s_marker >= s_plot_rect.w) s_marker=s_plot_rect.w-1;

    bool pixels = true;
    if (fall_h > 0) {
        const tui_rect fr = tui_rect_make(s_plot_rect.x, body.y + spec_h,
                                          s_plot_rect.w, fall_h);
        pixels = draw_pixels(sf, fr);
        if (!pixels) draw_falls(sf, fr);
#ifdef LSSIM_AIR
        if (s_interactive && getenv("LSSIM_LAYOUT")) {
            int cw,ch,ox,oy;
            ls_tui_geometry(NULL,NULL,&cw,&ch);
            ls_tui_inset(&ox,&oy);
            printf("layout-live %d,%d,%d,%d %u %u %u\n",ox+fr.x*cw,oy+fr.y*ch,
                   fr.w*cw,fr.h*ch,s_dial,s_center,s_width);
        }
#endif
        draw_stall(sf, fr);
    }
    if (spec_h > 0) {
        const tui_rect sr = tui_rect_make(s_plot_rect.x, body.y, s_plot_rect.w, spec_h);
        if (!pixels || !draw_trace(sf, sr)) draw_spectrum(sf, sr);
    }

    s_arrow = s_interactive ? scope_arrow(sf,s_plot_rect,s_dial,s_center,s_width,
             scope_col(s_dial,s_feed.center_hz,s_native_span,2)<0) : tui_rect_make(0,-1,0,0);
    s_st.scale_lo  = (uint8_t)s_auto_lo;
    s_st.scale_hi  = (uint8_t)s_auto_hi;
    s_st.scale_top = (uint8_t)s_auto_top;
    s_st.bins = s_plot_rect.w;
    s_st.rows = fall_h * ((s_cfg.grain == LS_WF_GRAIN_DENSE) ? 2 : 1);
    s_st.hist_rows = s_filled;
    s_st.ready = (s_hist != NULL);
    s_st.age_ms = s_last_push_us
        ? (uint32_t)((esp_timer_get_time() - s_last_push_us) / 1000) : 0;
    s_st.draw_us = (uint32_t)(esp_timer_get_time() - t0);
    if (s_st.draw_us > s_st.worst_us) s_st.worst_us = s_st.draw_us;

    if (heading) draw_header(sf, tui_rect_make(body.x+1,body.y-1,body.w-2,1), header);
    if (readout.h) draw_readout(sf, readout, falls_face && header && s_plot_rect.h >= 4);

    /* Embedded panes have no controls or frequency scale of their own, so
       keep the active display crop legible without changing their layout. */
    if (!chrome && !heading && s_zoom > 1) {
        char zoom[8];
        snprintf(zoom, sizeof(zoom), "%ux", s_zoom);
        const int x = area.x + area.w - (int)strlen(zoom) - 1;
        tui_put_str(sf, area, x, area.y, zoom, LS_ATTR_DIM);
    }
}

static uint32_t s_full_draw_sequence;
uint32_t ls_wf_full_draw_sequence(void) { return s_full_draw_sequence; }
void ls_wf_note_full_view(void) { s_full_draw_sequence++; }
void ls_wf_draw(tui_surface *sf, tui_rect area) { ls_wf_draw_header(sf, area, NULL); }

void ls_wf_draw_header(tui_surface *sf, tui_rect area, const ls_wf_header_t *header)
{
    ls_wf_note_full_view();
    layout_and_draw(sf, area, true, false, NULL, header);
}

tui_rect ls_wf_draw_live(tui_surface *sf, tui_rect area, const ls_wf_header_t *header, bool footer)
{
    ls_wf_note_full_view();
    tui_rect line = tui_rect_make(area.x+1,area.y,area.w-2,1);
    if (footer) area.h--;
    area.y++;
    area.h--;
    layout_and_draw(sf, area, false, false, NULL, header);
    draw_header(sf, line, header);
    if (footer) {
        line.y = area.y + area.h;
        draw_readout(sf, line, s_plot_rect.h >= 4);
    }
    return s_plot_rect;
}
void ls_wf_draw_mini(tui_surface *sf, tui_rect area) { layout_and_draw(sf, area, false, false, NULL, NULL); }

tui_rect ls_wf_draw_falls(tui_surface *sf, tui_rect area, const char *face_keys)
{
    ls_wf_note_full_view();
    layout_and_draw(sf, area, true, true, face_keys, NULL);
    return s_plot_rect;
}

tui_rect ls_wf_draw_falls_header(tui_surface *sf, tui_rect area, const ls_wf_header_t *header)
{
    ls_wf_note_full_view();
    layout_and_draw(sf, area, true, true, NULL, header);
    return s_plot_rect;
}

void ls_wf_stats(ls_wf_stats_t *out)
{
    if (!out) return;
    *out = s_st;
    out->pix_updates = s_pix_updates;
    out->pix_lines = s_pix_lines;
    out->last_push_ms = (uint32_t)(s_last_push_us / 1000);
}

uint32_t ls_wf_seq(void) { return s_seq; }

const char *ls_wf_idle_reason(void)
{
    /* Order matters: with no owner there is no buffer either, so asking
       about PSRAM first would report the wrong one of the two. */
    if (s_owner == LS_WF_OWNER_NONE)
        return "no receiver is producing a spectrum";
    if (!s_st.ready)
        return "no PSRAM for the history buffer";
    /* HELD before empty, because held is WHY it is empty. */

    if (s_cfg.paused)
        return "HELD";
    if (s_st.hist_rows == 0 && !s_have_preview)
        return "waiting for the receiver";
    return NULL;
}
const ls_wf_cfg_t *ls_wf_cfg(void)   { cfg_load(); return &s_cfg; }

LS_COLD void ls_wf_cfg_set(const ls_wf_cfg_t *cfg)
{
    if (!cfg) return;
    cfg_load();
    s_cfg = *cfg;
    if (s_cfg.avg   < 1) s_cfg.avg = 1;
    if (s_cfg.decim < 1) s_cfg.decim = 1;
    if (s_cfg.range < 4) s_cfg.range = 4;
    if (s_cfg.range > 16) s_cfg.range = 16;
    if (s_cfg.palette >= LS_WF_PAL__COUNT) s_cfg.palette = 0;
    if (s_cfg.grain >= LS_WF_GRAIN__COUNT) s_cfg.grain = 0;
    if (s_cfg.split_pct > 100) s_cfg.split_pct = 100;
    cfg_save();
}

#ifndef ESP_PLATFORM
static int brightest(const uint8_t *line, int px, int *gaps)
{
    int top = -1, from = 0, to = 0;
    for (int x = 0; x < px; x++) {
        int v = 0;
        if (s_pix.first[x] >= 0) for (int b = s_pix.first[x]; b <= s_pix.last[x] && b < s_nbins; b++) if (line[b] > v) v = line[b];
        if (!v && gaps) ++*gaps;
        if (v > top) { top = v; from = x; }
        if (v == top && to >= x - 1) to = x;
        else if (from == x) to = x;
    }
    return top < 128 ? -1 : (from + to) / 2;
}
bool ls_wf_probe(ls_wf_probe_t *o)
{
    if (!s_have_feed || !s_feed.span_hz || !s_nbins || s_plot_rect.w < 1) return false;
    *o = (ls_wf_probe_t){ .box = { s_plot_rect.x, s_plot_rect.y, s_plot_rect.w, s_plot_rect.h }, .trace = -1, .fall = -1, .dial = -1, .mark = -1 };
    int first, count;
    visible_bins(&first, &count);
    o->bins = count;
    o->width = (double)s_feed.span_hz * count / s_nbins;
    o->left = (double)s_feed.center_hz - s_feed.span_hz / 2.0 + (double)s_feed.span_hz * first / s_nbins;
    ls_wf_noise_at(&o->noise, &o->level);
    o->peak_db = s_feed.floor_db + (s_feed.top_db - s_feed.floor_db) * peak_now() / 255.0f;
    o->px = s_pix.w;
    if (s_plot_drawn && s_pix.w) {
        int best = INT16_MAX, from = 0, to = 0;
        for (int x = 0; x < s_pix.w; x++) {
            const int t = s_plot_drawn->col[x].top;
            if (t < best) { best = t; from = to = x; }
            else if (t == best && to == x - 1) to = x;
        }
        o->trace = (from + to) / 2;
        o->dial = s_plot_drawn->dial; o->mark = s_plot_drawn->mark;
        o->dial_hz = s_interactive ? s_dial : ls_wf_marker_hz();
        o->mark_hz = s_interactive ? s_scope.mark : 0;
    }
    if (!s_pix.img || !s_pix.hist || !s_pix.filled) return true;
    for (int k = 0; k < s_pix.filled && k < s_pix.h; k++) {
        const uint8_t *line = s_pix.hist + (size_t)((s_pix.head - k + s_pix.lines) % s_pix.lines) * s_pix.bins;
        const int at = brightest(line, s_pix.w, k ? NULL : &o->gaps);
        if (!k) o->fall = at;
        o->lines++;
        if (at >= 0 && o->fall >= 0 && abs(at - o->fall) > 2 + 2 * s_pix.w / count) o->stray++;
    }
    return true;
}
#endif
