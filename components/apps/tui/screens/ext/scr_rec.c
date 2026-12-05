/* Capture level and receiver-rate history.
   Use the nonblocking hub status; probe storage only on entry.
   Keep line charts so steady rates do not fill the plot. */
#include "../../ls_radio_panel.h"
#include "../../ls_tui_screen.h"

#include "esp_timer.h"
#include "esp_attr.h"
#include "../../ls_motion.h"
#include "../../ls_rec_replay.h"
#include "../../ls_catch_ui.h"
#include "apps/rec/rec_catch.h"
#include "ls_mixrf.h"
#include "ls_lora.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "../../ls_tui.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_deskframe.h"
#include "apps/rec/rec_state.h"
#include "apps/rec/rec_watch.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_field.h"
#include "core/ls_time.h"
#include "core/ls_track_log.h"
#include "ls_textpack.h"

extern const ls_tui_screen_t ls_scr_subghz;
extern const ls_tui_screen_t ls_scr_rec;
extern const ls_tui_screen_t ls_scr_gps;
extern const ls_tui_screen_t ls_scr_journal;
extern void ls_scr_journal_rec_view(void);
static bool gps_view;
/* What each radio records, by the RADIO picker's numbers. Three capture raw
   signal through SUB-GHZ - pulses from the RTL-SDR and the CC1101, FSK from
   the LoRa chip - the GPS keeps a track, and the rest write their readings
   as CSV through JOURNAL. Metadata is not raw signal capture. */
typedef struct { const char *format; ls_field_source_t field; } recorder_source_t;
static const recorder_source_t RECORDS[LS_RSEL_RADIOS] = {
    [LS_RSEL_SDR_RTL]    = {"OOK pulse captures", LS_FIELD_RTL},
    [LS_RSEL_SDR_HACKRF] = {"CSV receiver metadata", LS_FIELD_HACKRF},
    [LS_RSEL_LORA]       = {"FSK captures", LS_FIELD_LORA},
    [LS_RSEL_CC1101]     = {"OOK pulse captures", LS_FIELD_CC1101},
    [LS_RSEL_NRF24]      = {"CSV survey metadata", LS_FIELD_NRF24},
    [LS_RSEL_NFC]        = {"CSV field metadata", LS_FIELD_NFC},
    [LS_RSEL_WIFI]       = {"CSV link metadata", LS_FIELD_WIFI},
    [LS_RSEL_BLE]        = {"CSV link metadata", LS_FIELD_BLE},
    [LS_RSEL_GPS]        = {"Position track to SD", LS_FIELD_NONE},
};
static ls_rsel_radio_t recorder_radio = LS_RSEL_SDR_RTL;
static bool recorder_loaded;
/* MeshCore's traffic as CSV: not a radio of REC's own, so it is a row below
   the radios in the same picker. */
static bool recorder_mesh;
static ls_rsel_extra_t MESH_ROW[] = { { "Mesh traffic", "CSV of what MeshCore hears" } };
static bool captures(ls_rsel_radio_t r) { return rec_source_of_radio(r) < REC_SOURCE_COUNT; }
static bool metadata(ls_rsel_radio_t r) { return !captures(r) && r != LS_RSEL_GPS; }
/* A capture radio is whatever SUB-GHZ is set to: the two share one
   receiver, so REC names the one actually set. */
static ls_rsel_radio_t recorder_in_use(void)
{
    return captures(recorder_radio) ? rec_source_radio(rec_watch_source()) : recorder_radio;
}
static tui_rect source_bar;
static char recorder_hint[80];

static uint64_t s_free_bytes;
static bool     s_free_known;

/* Sample at 320 ms intervals; reset across missing data or retunes. */
#define HIST      128
#define SAMPLE_US 320000

static uint16_t s_mag[HIST];
static uint16_t s_thresh[HIST];
static int s_level_top = 64;
static int s_scale_quiet;
static uint16_t s_rate[HIST];
static int      s_head = -1;      /* -1 until the first sample */
static int      s_filled;
static int64_t s_last_sample;
static uint32_t s_freq;

/* Blink the recording indicator while capturing. */
static uint32_t s_blink;

static void on_enter(void)
{
    /* Filesystem call, once, off the draw path. */
    s_free_bytes = rec_dir_free_bytes();
    s_free_known = true;

    s_head = -1;
    s_filled = 0;
    s_last_sample = 0;
    s_level_top = 64;
    s_scale_quiet = 0;
}

static bool sample(const rec_hub_status_t *st)
{
    const int64_t now = esp_timer_get_time();
    if (!st->receiver_streaming || st->freq_hz != s_freq ||
        (s_filled && now - s_last_sample > SAMPLE_US * 2)) {
        s_head = -1;
        s_filled = 0;
        s_last_sample = 0;
        s_level_top = 64;
        s_scale_quiet = 0;
    }
    s_freq = st->freq_hz;
    if (!st->receiver_streaming) return false;
    if (s_filled && now - s_last_sample < SAMPLE_US) return false;
    s_last_sample = now;
    s_head = (s_head + 1) % HIST;
    s_mag[s_head]  = (uint16_t)(st->mag_now > 65535 ? 65535 :
                                st->mag_now < 0 ? 0 : st->mag_now);
    /* Keep threshold and scale on the same clock as the trace. */
    s_thresh[s_head] = (uint16_t)(st->mag_thresh > 65535 ? 65535 :
                                 st->mag_thresh < 0 ? 0 : st->mag_thresh);
    /* Rate in KiB/s, so the ring stays 16 bit up to 64 MB/s - far past what
       an SD card on this bus will ever take. */
    s_rate[s_head] = (uint16_t)(st->bytes_sec / 1024u);
    if (s_filled < HIST) s_filled++;
    return true;
}

static void row(tui_surface *sf, tui_rect a, int y, const char *label,
                const char *value, uint8_t va)
{
    tui_put_str(sf, a, a.x + 2, a.y + y, label,
                TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, a, a.x + 14, a.y + y, value, va);
}

static const char *phase_name(rec_phase_t p)
{
    switch (p) {
    case REC_IDLE:      return "idle";
    case REC_ARMED:     return "armed";
    case REC_CAPTURING: return "CAPTURING";
    case REC_DONE:      return "done";
    default:            return "?";
    }
}

/* Newest sample at right; leave missing columns empty.
   Draw the threshold before the trace and label the scale at the call site. */
static void chart(tui_surface *sf, tui_rect a, int x, int y, int w, int h,
                  const uint16_t *ring, const uint16_t *thresholds,
                  int lo, int top, int mark,
                  uint8_t trace_at, uint8_t hot_at, uint8_t mark_at)
{
    const int span = top - lo;
    if (w < 4 || h < 2 || span <= 0) return;

    /* The threshold first, so the trace draws over it where they meet. */
    if (mark >= lo && mark <= top) {
        const int my = y + h - 1 - ((mark - lo) * (h - 1) / span);
        for (int i = 0; i < w; i++)
            tui_put_char(sf, a, x + i, my, (i & 1) ? '-' : ' ', mark_at);
    }

    if (s_head < 0) return;

    int prev_cell = -1;
    for (int i = 0; i < w; i++) {
        const int back = w - 1 - i;
        if (back >= s_filled) { prev_cell = -1; continue; }
        const int idx = (s_head - back + HIST * 2) % HIST;

        int v = ring[idx];
        if (v > top) v = top;
        if (v < lo)  v = lo;

        const int eighths = (v - lo) * (h * 8) / span;
        int cell = eighths / 8;
        int rem  = eighths % 8;
        if (cell >= h) { cell = h - 1; rem = 8; }
        if (!rem) rem = 1;      /* a sample at the baseline is still a sample */

        /* Historical colors use the threshold at acquisition. */
        const int threshold = thresholds ? thresholds[idx] : mark;
        const uint8_t at = (threshold > 0 && ring[idx] >= threshold)
                           ? hot_at : trace_at;

        /* Join it to the sample before it.

           Without this the chart is a scatter of single marks and the eye
           has to do the joining, which it does badly when the gaps are
           large - a burst forty cells above the floor read as two unrelated
           specks. The run is drawn first and the sample's own glyph over
           it, so the endpoint keeps its sub-cell position. */
        if (prev_cell >= 0 && prev_cell != cell) {
            const int from = (prev_cell < cell) ? prev_cell + 1 : cell + 1;
            const int to   = (prev_cell < cell) ? cell : prev_cell;
            for (int c = from; c <= to; c++)
                tui_put_char(sf, a, x + i, y + h - 1 - c, '|', at);
        }

        tui_put_char(sf, a, x + i, y + h - 1 - cell, LS_TUI_TRACE(rem), at);
        prev_cell = cell;
    }
}

/* The range the samples actually occupy.

   Both ends, because scaling from zero is what turned a steady write rate
   into a filled rectangle. A trace of 497..503 against a 0..503 scale is a
   flat line at the top; against 495..505 it is the shape it really has. The
   baseline is only lifted when the samples sit well clear of zero, so a
   chart of something that genuinely idles at nothing still shows that. */
static void ring_range(const uint16_t *ring, int *out_lo, int *out_top)
{
    int lo = 65535, hi = 0;
    for (int i = 0; i < s_filled; i++) {
        if (ring[i] < lo) lo = ring[i];
        if (ring[i] > hi) hi = ring[i];
    }
    if (s_filled == 0) { lo = 0; hi = 0; }

    int base = 0;
    if (lo > hi / 4 && hi > 0) {
        const int pad = (hi - lo) / 4 + 1;
        base = lo - pad;
        if (base < 0) base = 0;
    }
    *out_lo  = base;
    *out_top = hi;
}

static void human_bytes(char *buf, size_t len, uint64_t n)
{
    if (n >= 1024ull * 1024 * 1024) snprintf(buf, len, "%.1f GB", (double)n / (1024.0 * 1024 * 1024));
    else if (n >= 1024ull * 1024)   snprintf(buf, len, "%.1f MB", (double)n / (1024.0 * 1024));
    else if (n >= 1024ull)          snprintf(buf, len, "%.1f kB", (double)n / 1024.0);
    else                            snprintf(buf, len, "%u B", (unsigned)n);
}

/* ------------------------------------------------------------------ parts */

static void draw_facts(tui_surface *sf, tui_rect a, const rec_hub_status_t *st)
{
    const uint8_t val  = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t good = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    const uint8_t hot  = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t dim  = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    char buf[48];

    row(sf, a, 1, "state", phase_name(st->phase),
        st->phase == REC_CAPTURING ? hot : st->phase == REC_ARMED ? val : dim);
    /* The recording light. One cell, immediately before the word it
       is redundant with as text and not redundant with as motion - see the
       note by s_blink. Drawn after the row itself so it sits on top of
       whatever blank column CAPTURING's left edge leaves there. */
    if (st->phase == REC_CAPTURING && ((s_blink / 12) & 1))
        tui_put_char(sf, a, a.x + 13, a.y + 1, LS_TUI_SHADE_FULL, hot);

    snprintf(buf, sizeof(buf), "%.4f MHz", (double)st->freq_hz / 1e6);
    if (ls_dui_desk()) {                 /* a desk window: the frequency on a VFD */
        row(sf, a, 2, "frequency", "", val);
        ls_dui_vfd(sf, tui_rect_make(a.x + 13, a.y + 2, (int)strlen(buf) + 2, 1), buf, LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
    } else
    row(sf, a, 2, "frequency", buf, val);

    row(sf, a, 3, "receiver", st->receiver_streaming ? "streaming" : "stopped",
        st->receiver_streaming ? good : dim);

    snprintf(buf, sizeof(buf), "%u", (unsigned)st->captures);
    row(sf, a, 4, "captures", buf, st->captures ? good : dim);

    if (a.h > 6) {
        snprintf(buf, sizeof(buf), "%d", st->edges);
        row(sf, a, 5, "edges", buf, st->edges ? val : dim);
    }

    if (a.h > 7 && s_free_known) {

        const bool known = (s_free_bytes != UINT64_MAX);
        if (known) human_bytes(buf, sizeof(buf), s_free_bytes);
        else       snprintf(buf, sizeof(buf), "no card");
        row(sf, a, 6, "free", buf,
            !known                               ? hot
            : s_free_bytes < 32ull * 1024 * 1024 ? hot : dim);
    }
}

/* Shrink only after ten samples fit a smaller visible range. */
static void level_scale(int width)
{
    int peak = 0;
    for (int back = 0; back < s_filled && back < width; back++) {
        const int i = (s_head - back + HIST) % HIST;
        if (s_mag[i] > peak) peak = s_mag[i];
        if (s_thresh[i] > peak) peak = s_thresh[i];
    }
    peak += peak / 4;
    int want = 64;
    while (want < peak && want < 65536) want *= 2;
    if (want > s_level_top || (want < s_level_top && ++s_scale_quiet >= 10)) {
        s_level_top = want;
        s_scale_quiet = 0;
    } else if (want == s_level_top) {
        s_scale_quiet = 0;
    }
}

/* A chart's box: on the desk an etched group with the chart's rows on black
   glass (chart() draws at x+1, y+1, w-2, h-5); elsewhere the house panel. */
static void rec_chart_box(tui_surface *sf, tui_rect a, const char *title, const char *caption)
{
    if (!ls_dui_desk()) { ls_panel_box(sf, a, title, TUI_CYAN); return; }
    ls_dui_group(sf, a, caption);
    if (a.h < 7 || a.w < 24) return;
    const tui_rect g = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 5);
    tui_fill(sf, g, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_ink_keep(g);
}

static void draw_level(tui_surface *sf, tui_rect a, const rec_hub_status_t *st,
                       bool sampled)
{
    const uint8_t dim = LS_ATTR_DIM;
    const uint8_t val  = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    const uint8_t hot  = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const uint8_t on   = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    char buf[48];

    rec_chart_box(sf, a, "LEVEL", "Level");
    if (a.h < 7 || a.w < 24) return;

    if (sampled) level_scale(a.w - 2);
    /* A zero baseline and delayed scale changes keep the trace readable. */
    const int lo = 0, top = s_level_top;
    const int level = s_head >= 0 ? s_mag[s_head] : 0;
    const int threshold = s_head >= 0 ? s_thresh[s_head] : 0;

    const int h = a.h - 5;
    /* On the desk the chart is art on glass: its own literal inks, not the
       scheme's good / warn / bad, which change from scheme to scheme. */
    const bool lit = ls_dui_desk();
    LS_DF_ART(sf, tui_rect_make(a.x + 1, a.y + 1, a.w - 2, h),
              chart(sf, a, a.x + 1, a.y + 1, a.w - 2, h, s_mag, s_thresh, lo, top, threshold,
                    lit ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : on,
                    lit ? TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK) : hot,
                    lit ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : val));

    LS_SNPRINTF(t_scr_rec_level_d_trigger_d, buf, sizeof(buf), "level %d  trigger %d",
             level, threshold);
    tui_put_str(sf, a, a.x + 2, a.y + a.h - 4, buf,
                (threshold > 0 && level >= threshold) ? hot : dim);
    LS_SNPRINTF(t_scr_rec_scale_d_d_raw, buf, sizeof(buf), "scale %d-%d raw; yellow = trigger", lo, top);
    tui_put_str(sf, a, a.x + 2, a.y + a.h - 3, buf, dim);
    tui_put_str(sf, a, a.x + 2, a.y + a.h - 2,
                !st->receiver_streaming ? "RX stopped: no live level" :
                st->phase == REC_ARMED ? "Armed: waiting for trigger" :
                st->phase == REC_CAPTURING ? "Capturing: red >= trigger" :
                "Preview: press ARM to capture", dim);
}

static void draw_rate(tui_surface *sf, tui_rect a, const rec_hub_status_t *st)
{
    const uint8_t dim = LS_ATTR_DIM;
    const uint8_t on  = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);

    rec_chart_box(sf, a, "RX RATE", "Receive rate");
    if (a.h < 7 || a.w < 24) return;

    int lo, top;
    ring_range(s_rate, &lo, &top);
    if (top < lo + 8) top = lo + 8;

    const int h = a.h - 5;
    /* On the desk the chart is art on glass: its own literal inks. */
    LS_DF_ART(sf, tui_rect_make(a.x + 1, a.y + 1, a.w - 2, h),
              chart(sf, a, a.x + 1, a.y + 1, a.w - 2, h, s_rate, NULL, lo, top, -1, on, on, LS_ATTR_DIM));

    const int now = (s_head >= 0) ? s_rate[s_head] : 0;
    char cap[80];
    LS_SNPRINTF(t_scr_rec_d_kib_s_auto, cap, sizeof(cap), "%d KiB/s  auto %d-%d", now, lo, top);
    tui_put_str(sf, a, a.x + 2, a.y + a.h - 4, cap, dim);
    const int visible = s_filled < a.w - 2 ? s_filled : a.w - 2;
    LS_SNPRINTF(t_scr_rec_1fs_ago_time_now, cap, sizeof(cap), "%.1fs ago <-- time --> now",
             visible > 1 ? (visible - 1) * (SAMPLE_US / 1000000.0) : 0.0);
    tui_put_str(sf, a, a.x + 2, a.y + a.h - 3, cap, dim);
    tui_put_str(sf, a, a.x + 2, a.y + a.h - 2,
                !st->receiver_streaming ? "RX stopped: no live samples" :
                !st->bytes_sec ? "Waiting for receiver samples" :
                "Receiver input, not disk writes", dim);
}

/* ------------------------------------------------------------------- draw */

#define REC_BTN_H 5

static tui_rect s_btn;

/* Whether a CAPTURE is running, which is not what rec_active() says. */

static bool capture_running(void)
{
    rec_hub_status_t st;
    memset(&st, 0, sizeof(st));
    rec_get_hub_status(&st);
    return st.phase == REC_ARMED || st.phase == REC_CAPTURING;
}

static bool lr_raw(void)
{ return rec_watch_source()==REC_SOURCE_SX1262 && ls_lora_chip()==LS_LORA_CHIP_LR20XX; }
static char iq_notice[112];
static void capture_toggle(void)
{
    if(lr_raw()) {
        if(rec_watch_iq_status(NULL,0))rec_watch_iq_stop();
        else if(rec_watch_iq_record(rec_get_freq()))iq_notice[0]=0;
        else if(!ls_lora_rx_range_ok(ls_lora_caps(),rec_get_freq(),rec_get_freq()))
            LS_SNPUTS(t_scr_rec_i_q_outside_range, iq_notice, sizeof(iq_notice), "I/Q: frequency outside the radio's range");
        else LS_SNPUTS(t_scr_rec_i_q_busy, iq_notice, sizeof(iq_notice), "I/Q: receiver busy or still loading");
        return;
    }
    if (capture_running()) rec_disarm();
    else                   rec_arm_request();
}

static void draw_button(tui_surface *sf, tui_rect a, bool active)
{
    s_btn = a;
    if (a.w < 8 || a.h < 3) { s_btn.w = 0; return; }

    const uint8_t hue = active ? (TUI_GREEN | TUI_BRIGHT) : TUI_CYAN;
    ls_panel_box(sf, a, NULL, hue);

    tui_rect f = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    if (f.w <= 0 || f.h <= 0) return;
    ls_fill_dither(sf, f, active ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);
    ls_dither_label(sf, f, (f.h - 1) / 2, active ? "STOP" : "ARM",
                    TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
}

static void draw(tui_surface *sf, tui_rect area)
{
    const uint8_t frame = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t dim   = TUI_ATTR(TUI_WHITE, TUI_BLACK);
    char buf[48];

    rec_hub_status_t st;
    memset(&st, 0, sizeof(st));
    rec_get_hub_status(&st);
    const bool sampled = sample(&st);
    char stamp[LS_TIME_STAMP_MAX];
    if(st.captures || st.phase==REC_CAPTURING)
        ls_time_render_stamp_at(stamp,sizeof(stamp),0,(int64_t)st.capture_uptime_s*1000000);
    else snprintf(stamp,sizeof(stamp),"-- / no capture");
    const bool desk = ls_dui_desk() && area.w >= 60;
    if (desk) {
        /* A desk window: the start time is the group's caption, ARM a key
           at its foot; no handheld slab of a button. */
        snprintf(buf, sizeof(buf), "Capture, started %s", stamp);
        ls_dui_group(sf, area, buf);
    } else {
    snprintf(buf,sizeof(buf),"CAPTURE START %s",stamp);
    tui_put_str(sf,area,area.x,area.y,buf,dim);
    area.y++;area.h--;
    }
    s_blink++;

    if (!desk) tui_box(sf, area, "CAPTURE", frame);

    tui_rect body = tui_rect_make(area.x + 1, area.y + 1,
                                  area.w - 2, area.h - 2);
    if (body.h < 6 || body.w < 14) return;
    if (desk) { body.x++; body.w -= 2; }      /* a cell inside the group each side */

    const int foot = (body.h > 10) ? 1 : 0;
    int usable = body.h - foot;

    s_btn.w = 0;
    if (desk) {
        const bool active = st.phase == REC_ARMED || st.phase == REC_CAPTURING;
        const ls_btn_t arm = { active ? "STOP" : "ARM", active ? "capture" : "wait for a signal", 0, active, false };
        const int y = body.y + body.h - 1;
        const int w = ls_key1_draw(sf, body, body.x + 1, y, &arm, false);
        s_btn = tui_rect_make(body.x + 1, y, w, 1);
        const char *d = rec_dir();
        snprintf(buf, sizeof(buf), "to %s", d ? d : "?");
        tui_put_str(sf, body, body.x + w + 3, y, buf, LS_ATTR_DIM);
        usable = body.h - 1;
    } else if (usable >= REC_BTN_H + 8) {
        draw_button(sf, tui_rect_make(body.x, body.y + usable - REC_BTN_H,
                                      body.w, REC_BTN_H),
                    st.phase == REC_ARMED || st.phase == REC_CAPTURING);
        usable -= REC_BTN_H;
    }

    if (ls_tui_is_wide()) {
        /* Landscape has width and not height: facts on the left, the two
           charts stacked on the right, both short. */
        tui_rect left, right;
        ls_tui_split(tui_rect_make(body.x, body.y, body.w, usable),
                     &left, &right);
        draw_facts(sf, left, &st);
        const int lh = (right.h * 3) / 5;
        draw_level(sf, tui_rect_make(right.x, right.y, right.w, lh), &st, sampled);
        if (right.h - lh >= 4)
            draw_rate(sf, tui_rect_make(right.x, right.y + lh, right.w,
                                        right.h - lh), &st);
    } else {
        /* Portrait has the height. The facts take what they need and the
           charts divide the rest, level getting the larger share because it
           is the one being read against a threshold. */
        const int facts_h = (usable > 22) ? 8 : 7;
        draw_facts(sf, tui_rect_make(body.x, body.y, body.w, facts_h), &st);

        const int rest = usable - facts_h;
        if (rest >= 8) {
            const int lh = (rest * 3) / 5;
            draw_level(sf, tui_rect_make(body.x, body.y + facts_h,
                                         body.w, lh), &st, sampled);
            draw_rate(sf, tui_rect_make(body.x, body.y + facts_h + lh,
                                        body.w, rest - lh), &st);
        } else if (rest >= 5) {
            draw_level(sf, tui_rect_make(body.x, body.y + facts_h,
                                         body.w, rest), &st, sampled);
        }
    }

    if (foot && !desk) {
        const char *d = rec_dir();
        snprintf(buf, sizeof(buf), "to %s", d ? d : "?");
        tui_put_str(sf, area, area.x + 2, area.y + area.h - 2, buf, dim);
    }
}

static bool key(ls_tk_t k, char ch)
{
    (void)ch;
    if (k == LS_TK_ENTER) {

        capture_toggle();
        return true;
    }
    return false;
}

/* The button, and nothing else. A tap anywhere else in this screen
   is claimed and ignored - see the note above draw_button for what it used
   to do instead. */
static bool touch(int col, int row)
{
    if (s_btn.w > 0 &&
        col >= s_btn.x && col < s_btn.x + s_btn.w &&
        row >= s_btn.y && row < s_btn.y + s_btn.h) {
        capture_toggle();
    }
    return true;
}

/* File replay is a workspace, not a picker that sends on selection. */
#define REPLAY_PREVIEW 128
static EXT_RAM_BSS_ATTR struct {
    subghz_file_t file;
    int32_t edges[REPLAY_PREVIEW];
    char path[160];
    char result[112];
    uint64_t preview_us;
    int n, selected, power;
    bool loaded, waiting;
    int64_t started, finished;
} player;
static bool rec_child_active;
static tui_rect replay_trace;
static ls_fresh_t replay_flash;
/* Whether a CC1101 sends the loaded file, as replay_file decides: OOK goes
   to an LR2021 when no CC1101 answers, and an FSK file with a CC1101 preset
   (what REC writes for an SX1262 or LR2021 capture) to the LoRa chip. The
   power steps are that radio's: the CC1101's -10 dBm is outside the LoRa
   chips' -9..+22, which refused every send of such a file. */
static bool player_on_cc(void)
{
    ls_mixrf_status_t mix;ls_mixrf_snapshot(&mix);
    if(subghz_file_is_ook(&player.file))return mix.cc || ls_lora_chip()!=LS_LORA_CHIP_LR20XX;
    return subghz_file_is_cc_fsk(&player.file) && (mix.cc || !subghz_file_is_fsk(&player.file));
}
static int replay_dbm(void) {return subghz_tx_step_dbm(player.power,player_on_cc());}
static void replay_poll(void)
{
    if(!player.waiting)return;
    char result[112];
    if(rec_watch_replay_status(result,sizeof(result)))return;
    player.waiting=false;player.finished=esp_timer_get_time();
    snprintf(player.result,sizeof(player.result),"%s",result[0]?result:"Replay ended without a result");
    ls_fresh_bump(&replay_flash);
}
static void replay_play(void)
{
    replay_poll();
    if(!player.loaded || player.waiting)return;
    if(!rec_watch_request_replay_file(player.path,replay_dbm())) {
        snprintf(player.result,sizeof(player.result),"%s",rec_watch_error()[0]?rec_watch_error():"Recorder loading; retry when ready");return;
    }
    player.waiting=true;player.started=esp_timer_get_time();player.finished=0;
    LS_SNPUTS(t_scr_rec_queued_waiting_for_radio, player.result, sizeof(player.result), "Queued - waiting for radio worker");
}
/* Weak: builds without FILES still link, and simply have nowhere to go. */
void ls_scr_files_return_to(int screen) __attribute__((weak));
static void replay_browse(void)
{
    for(int i=0;i<ls_tui_screen_count();i++)if(!strcmp(ls_tui_screen_name(i),"FILES")){
        ls_tui_screen_show(i);
        if(ls_scr_files_return_to)ls_scr_files_return_to(ls_tui_screen_index_of(&ls_scr_rec));
        break;
    }
}
/* Returns 2 when the operator asked to go and pick another file, which the
   host answers: REC opens FILES, SUB-GHZ goes back to its SAVED list. */
static int replay_control(int i)
{
    if(i==0)replay_play();
    else if(i==1 && !player.waiting && player.power>0)player.power--;
    else if(i==2 && !player.waiting && player.power<SUBGHZ_TX_STEPS-1)player.power++;
    else if(i==3 && !player.waiting)return 2;
    return 1;
}
static bool player_embedded;
/* SUB-GHZ's file page carries SEND, RENAME and DELETE on its own bar and
   draws the player under it without the player's. */
static bool player_bare;
void ls_rec_player_bare(bool bare){player_bare=bare;}
static void replay_draw(tui_surface *sf,tui_rect a)
{
    replay_poll();replay_trace=tui_rect_make(0,0,0,0);
    if(!player.loaded) {
        ls_panel_notice(sf,a,"REPLAY",player_embedded?"SAVED > pick a file":"FILES > capture > ACTIONS > REPLAY",
                        LS_TEXT(t_scr_rec_load_a_file_then, "Load a file, then press PLAY ONCE"));return;
    }
    char power[24];snprintf(power,sizeof(power),"%+d dBm",replay_dbm());
    ls_btn_t controls[]={
        {player.waiting?"BUSY":"PLAY ONCE",player.waiting?"WAIT":"TRANSMIT",'p',player.waiting,player.waiting},
        {"POWER-",power,'-',false,player.waiting || player.power==0},
        {"POWER+",power,'+',false,player.waiting || player.power==SUBGHZ_TX_STEPS-1},
        {player_embedded?"OTHER":"BROWSE",player_embedded?"FILE":"FILES",'o',false,player.waiting}};
    if(!player_bare) {
        int h=ls_tui_is_wide()?5:10;
        if(a.h<h+12)h=5;
        tui_rect bar=tui_rect_make(a.x,a.y,a.w,h);
        if(!ls_tui_is_wide() && bar.w>38){bar.x+=(bar.w-38)/2;bar.w=38;}
        ls_btn_bar_raised_slot(sf,bar,controls,4,-1,LS_BTN_SLOT_WATERFALL);
        a.y+=h;a.h-=h;
    }
    const bool ook=subghz_file_is_ook(&player.file);
    char title[40];
    /* The radio that will send it, as replay_file picks. */
    const bool on_cc=player_on_cc();
    if(subghz_file_is_iq(&player.file)) snprintf(title,sizeof(title),"REPLAY / LR2021 I/Q");
    else snprintf(title,sizeof(title),"REPLAY / %s %s",on_cc?"CC1101":ls_rsel_name(LS_RSEL_LORA),ook?"OOK":"FSK");
    if(ls_dui_desk())ls_dui_group(sf,a,title); else
    ls_panel_box(sf,a,title,TUI_CYAN);
    ls_motion_busy(sf,a,player.waiting);
    const uint8_t ink=TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK);
    const char *name=strrchr(player.path,'/');name=name?name+1:player.path;
    char text[112];
    tui_put_str(sf,a,a.x+2,a.y+1,name,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    LS_SNPRINTF(t_scr_rec_4f_mhz_s_0f, text,sizeof(text),"%.4f MHz  |  %s  |  %+.0f dBm nominal",player.file.freq_hz/1e6,subghz_file_is_iq(&player.file)?"I/Q 125 kS/s":ook?"RAW OOK":"RAW FSK",(double)replay_dbm());
    if(ls_dui_desk()){
        /* A desk window: the frequency on a VFD, the rest after it. */
        char mhz[24];snprintf(mhz,sizeof(mhz),"%.4f MHz",player.file.freq_hz/1e6);
        const int vw=(int)strlen(mhz)+2;
        ls_dui_vfd(sf,tui_rect_make(a.x+2,a.y+2,vw,1),mhz,LS_DUI_VFD_CYAN|LS_DUI_VFD_SMALL);
        const char *rest=strchr(text,'|');
        if(rest)tui_put_str(sf,a,a.x+3+vw,a.y+2,rest,ls_ink(LS_INK_TEXT,ink));
    } else
    tui_put_str(sf,a,a.x+2,a.y+2,text,ink);
    if(subghz_file_is_iq(&player.file))LS_SNPRINTF(t_scr_rec_2f_ms_lu_i, text,sizeof(text),"%.2f ms | %lu I/Q pairs | auto replay rate",player.file.span_us/1000.,(unsigned long)player.file.iq_samples);
    else LS_SNPRINTF(t_scr_rec_2f_ms_d_edges, text,sizeof(text),"%.2f ms  |  %d edges  |  one transmission",player.file.span_us/1000.,player.file.edges);
    tui_put_str(sf,a,a.x+2,a.y+3,text,LS_ATTR_DIM);
    if(a.h>=15 && player.n && player.preview_us) {
        replay_trace=tui_rect_make(a.x+3,a.y+6,a.w-6,a.h-12);
        if(replay_trace.h>12)replay_trace.h=12;
        LS_DF_ART_BEGIN(sf,replay_trace);   /* the trace on glass, in its own inks */
        tui_put_str(sf,a,a.x+2,a.y+5,LS_TEXT(t_scr_rec_stored_pulses_high_low, "STORED PULSES: HIGH / LOW"),ink);
        /* This sweep indicates worker activity, not measured RF position.
           Pulse geometry stays fixed while the palette and cursor move. */
        const int sweep_ms=350;
        const int trail=replay_trace.w/6>4?replay_trace.w/6:4;
        int head=-1;
        const int64_t now=esp_timer_get_time();
        if(player.waiting || player.finished) {
            int64_t elapsed=(now-player.started)/1000;
            if(elapsed<0)elapsed=0;
            /* Completion keeps this cycle's position, then lets the same
               blue trail leave the right edge. Never restart a green pass. */
            int64_t position=elapsed%sweep_ms;
            if(!player.waiting) {
                int64_t at_finish=(player.finished-player.started)/1000;
                if(at_finish<0)at_finish=0;
                position=at_finish%sweep_ms+(now-player.finished)/1000;
            }
            if(position>=0 && position*replay_trace.w/sweep_ms<replay_trace.w+trail)
                head=(int)(position*replay_trace.w/sweep_ms);
        }
        uint64_t sum=0;int edge=0,prev=-1,head_y=replay_trace.y;
        for(int x=0;x<replay_trace.w;x++) {
            uint64_t t=(uint64_t)x*player.preview_us/replay_trace.w;
            while(edge<player.n-1 && sum+(uint64_t)(player.edges[edge]<0?-(int64_t)player.edges[edge]:player.edges[edge])<=t) {
                sum+=player.edges[edge]<0?-(int64_t)player.edges[edge]:player.edges[edge];edge++;
            }
            int y=player.edges[edge]>0?replay_trace.y:replay_trace.y+replay_trace.h-1;
            uint8_t fg=edge==player.selected?(TUI_YELLOW|TUI_BRIGHT):TUI_GREEN;
            int distance=head-x;
            if(head>=0 && distance>=0 && distance<=trail) {
                fg=distance<trail/3?(TUI_CYAN|TUI_BRIGHT):distance<2*trail/3?(TUI_BLUE|TUI_BRIGHT):TUI_BLUE;
                if(distance==0)fg=TUI_WHITE|TUI_BRIGHT;
            }
            if(x==head)head_y=y;
            uint8_t color=ls_ink_hue(TUI_ATTR(fg,TUI_BLACK));
            if(prev>=0 && prev!=y)for(int k=replay_trace.y;k<replay_trace.y+replay_trace.h;k++)tui_put_char(sf,a,replay_trace.x+x,k,'|',color);
            tui_put_char(sf,a,replay_trace.x+x,y,'-',color);prev=y;
        }
        if(head>=0 && head<replay_trace.w) {
            uint8_t glow_ink=TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK);
            for(int y=replay_trace.y;y<replay_trace.y+replay_trace.h;y++)
                tui_put_char(sf,a,replay_trace.x+head,y,y==head_y?'+':':',glow_ink);
        }
        LS_DF_ART_END();
        LS_SNPRINTF(t_scr_rec_0_2f_ms_first, text,sizeof(text),"0 -> %.2f ms  (first %d/%d edges)",player.preview_us/1000.,player.n,player.file.edges);
        tui_put_str(sf,a,a.x+2,replay_trace.y+replay_trace.h,text,LS_ATTR_DIM);
        int32_t v=player.edges[player.selected];
        LS_SNPRINTF(t_scr_rec_tap_trace_d_s, text,sizeof(text),"Tap trace: #%d %s %lu us",player.selected+1,v>0?"HIGH":"LOW",(unsigned long)(v<0?-(int64_t)v:v));
        if(ls_dui_desk() && !strncmp(text,"Tap trace:",10)){memmove(text+6,text+9,strlen(text+9)+1);memcpy(text,"Picked",6);}
        tui_put_str(sf,a,a.x+2,replay_trace.y+replay_trace.h+1,text,ink);
    }
    if(player.waiting)LS_SNPRINTF(t_scr_rec_c_working_1fs_one, text,sizeof(text),"%c Working %.1fs - one bounded send",ls_motion_pip(true),(esp_timer_get_time()-player.started)/1e6);
    else snprintf(text,sizeof(text),"%s",player.result[0]?player.result:player_bare?"READY - SEND transmits it once":"READY - press PLAY ONCE to transmit");
    uint8_t level=ls_fresh_level(&replay_flash,1500);
    uint8_t result_color=player.waiting || !player.result[0]?TUI_CYAN:
                         !strncmp(player.result,"Sent",4)?TUI_GREEN:TUI_RED;
    tui_put_str(sf,a,a.x+2,a.y+a.h-3,text,ls_fresh_attr(level,TUI_WHITE,result_color,TUI_BLACK));
    const char *hint=player.waiting?"White line = activity, not RF progress":"Yellow = selected pulse; LEFT/RIGHT moves it";
    if(subghz_file_is_iq(&player.file)) {
        unsigned long rate=0;const char *at=strstr(player.result,"rate=");
        if(strstr(player.result,"path=OOK-regen"))hint="OOK rebuilt from edges";
        else if(at && sscanf(at,"rate=%lu",&rate)==1) {
            LS_SNPRINTF(t_scr_rec_i_q_at_lu, text,sizeof(text),"I/Q at %lu S/s; carrier centered, gaps zeroed",rate);hint=text;
        } else hint="OOK from edges or I/Q at auto rate";
    }
    tui_put_str(sf,a,a.x+2,a.y+a.h-2,hint,LS_ATTR_DIM);
}
/* 0 not handled, 1 handled, 2 the operator wants another file. */
static int replay_key_result(ls_tk_t k,char c)
{
    if(k==LS_TK_ENTER || c=='p'||c=='P')return replay_control(0);
    if(c=='-')return replay_control(1);
    if(c=='+' || c=='=')return replay_control(2);
    if(c=='o'||c=='O')return replay_control(3);
    if(k==LS_TK_LEFT && player.selected>0){player.selected--;return 1;}
    if(k==LS_TK_RIGHT && player.selected+1<player.n){player.selected++;return 1;}
    return 0;
}
static int replay_touch_result(int x,int y)
{
    int b=ls_btn_hit_slot(x,y,LS_BTN_SLOT_WATERFALL);
    if(b>=0)return replay_control(b);
    if(tui_rect_contains(replay_trace,x,y) && player.preview_us) {
        uint64_t t=(uint64_t)(x-replay_trace.x)*player.preview_us/replay_trace.w,sum=0;
        for(int i=0;i<player.n;i++) {sum+=player.edges[i]<0?-(int64_t)player.edges[i]:player.edges[i];if(sum>t){player.selected=i;break;}}
    }
    return 1;
}
static bool recorder_csv(void) { return recorder_mesh || metadata(recorder_radio); }
static const ls_tui_screen_t *recorder_child(void) { return recorder_csv() ? &ls_scr_journal : gps_view ? &ls_scr_gps : &ls_scr_subghz; }
static char recorder_notice[72];
static int64_t recorder_notice_until;
static const char *recorder_busy_reason(void)
{
    if(rec_watch_iq_status(NULL,0))return "Stop I/Q recording before changing radio";
    if(rec_watch_enabled())return "Stop WATCH before changing radio";
    if(rec_watch_scan_busy())return "Stop SCAN before changing radio";
    if(rec_watch_learn_busy())return "Stop LEARN before changing radio";
    if(rec_watch_replay_status(NULL,0))return "Wait for replay before changing radio";
    if(ls_field_recording())return "Stop CSV recording before changing radio";
    if(ls_track_rec_running())return "Stop GPS track before changing radio";
    return NULL;
}
static bool recorder_busy(void) { return recorder_busy_reason()!=NULL; }
static void recorder_refusal(const char *why)
{
    snprintf(recorder_notice,sizeof(recorder_notice),"%s",why);
    recorder_notice_until=esp_timer_get_time()+4000000;
}
static void recorder_source_done(ls_rsel_radio_t radio)
{
    const ls_rsel_radio_t was = recorder_in_use();
    if(recorder_busy() ||
       (metadata(radio) && (!ls_field_start() || !ls_field_source(RECORDS[radio].field)))) {
        ls_rsel_set(LS_RSEL_REC, was);
        return;
    }
    if(captures(radio) && !ls_scr_subghz_choose_source(radio)) {
        ls_rsel_set(LS_RSEL_REC,was);
        recorder_refusal(LS_TEXT(t_scr_rec_radio_selection_refused_stop, "Radio selection refused; stop the current operation"));
        return;
    }
    /* The hosted screen changes only when the kind of recording does: a
       new capture radio keeps SUB-GHZ on the page it was showing. */
    const ls_tui_screen_t *old = recorder_child();
    recorder_mesh = false;
    recorder_radio = radio;
    gps_view = radio == LS_RSEL_GPS;
    const ls_tui_screen_t *next = recorder_child();
    if(next != old && old->leave) old->leave();
    if(next != old && next->enter) next->enter();
    if(metadata(radio)) ls_scr_journal_rec_view();
}
static void recorder_mesh_done(int row)
{
    (void)row;
    if(recorder_busy() || !ls_field_start() || !ls_field_source(LS_FIELD_MESH)) return;
    const ls_tui_screen_t *old = recorder_child();
    recorder_mesh = true;
    gps_view = false;
    const ls_tui_screen_t *next = recorder_child();
    if(next != old && old->leave) old->leave();
    if(next != old && next->enter) next->enter();
    ls_scr_journal_rec_view();
}
static void recorder_sources(void)
{
    const char *why=recorder_busy_reason();
    if(why){recorder_refusal(why);return;}
    recorder_notice[0]=0;
    MESH_ROW[0].detail = recorder_mesh ? "selected" : "CSV of what MeshCore hears";
    ls_rsel_open_with(LS_RSEL_REC,recorder_source_done,MESH_ROW,1,recorder_mesh_done);
}
static int pending_page=-1;
extern void ls_scr_subghz_host(void (*radio)(void), void (*files)(void));
extern void ls_scr_subghz_show(int which);
static void recorder_enter(void)
{
    /* Where it was left, across a reboot too; a capture radio then follows
       whatever SUB-GHZ is set to. */
    if(!recorder_loaded) {
        recorder_loaded = true;
        recorder_radio = ls_rsel_get(LS_RSEL_REC);
        gps_view = recorder_radio == LS_RSEL_GPS;
        if(metadata(recorder_radio) && (!ls_field_start() || !ls_field_source(RECORDS[recorder_radio].field)))
            recorder_radio = LS_RSEL_SDR_RTL;
    }
    ls_rsel_track(LS_RSEL_REC,recorder_in_use);
    /* SUB-GHZ is REC's capture face: one RADIO (this app's list, with GPS
       and mesh metadata on it) and FILES on its own bar. */
    ls_scr_subghz_host(recorder_sources,replay_browse);
    replay_poll();
    rec_child_active=true;
    const ls_tui_screen_t *c=recorder_child();
    if(c->enter)c->enter();
    if(recorder_csv())ls_scr_journal_rec_view();
    if(pending_page>=0 && c==&ls_scr_subghz){ls_scr_subghz_show(pending_page);}
    pending_page=-1;
}
static void recorder_leave(void)
{
    if(rec_child_active){const ls_tui_screen_t *c=recorder_child(); if(c->leave)c->leave();}
    rec_child_active=false;
    ls_scr_subghz_host(NULL,NULL);
}
bool ls_rec_player_load(const char *path,const subghz_file_t *f,const int32_t *edges)
{
    replay_poll();
    if(player.waiting || !path || strlen(path)>=sizeof(player.path) || !f || !edges ||
       (!subghz_file_is_ook(f) && !subghz_file_is_cc_fsk(f) && !subghz_file_is_fsk(f) && !subghz_file_is_iq(f)))return false;
    snprintf(player.path,sizeof(player.path),"%s",path);player.file=*f;
    player.n=f->edges<REPLAY_PREVIEW?f->edges:REPLAY_PREVIEW;
    player.preview_us=0;player.selected=0;player.power=0;player.result[0]=0;player.finished=0;
    for(int n=0;n<player.n;n++){player.edges[n]=edges[n];player.preview_us+=edges[n]<0?-(int64_t)edges[n]:edges[n];}
    if(subghz_file_is_iq(f))player.file.span_us=(uint64_t)f->iq_samples*8;
    player.loaded=true;
    ls_fresh_bump(&replay_flash);return true;
}
/* A file picked in FILES opens in the player, in SUB-GHZ. REC is no longer
   an app of its own (it hosted SUB-GHZ for the capture radios); the player
   and the recorder tools live on here for SUB-GHZ. */
extern bool ls_scr_subghz_open(int which);
bool ls_scr_rec_replay_file(const char *path,const subghz_file_t *f,const int32_t *edges)
{
    if(!ls_rec_player_load(path,f,edges))return false;
    return ls_scr_subghz_open(0);
}
void ls_rec_player_draw(tui_surface *sf,tui_rect a){player_embedded=true;replay_draw(sf,a);}
int  ls_rec_player_key(ls_tk_t k,char c){return replay_key_result(k,c);}
int  ls_rec_player_touch(int x,int y){return replay_touch_result(x,y);}
bool ls_rec_player_busy(void){replay_poll();return player.waiting;}
void ls_rec_player_set_power(int step){if(!player.waiting && step>=0 && step<SUBGHZ_TX_STEPS)player.power=step;}
int  ls_rec_player_power(void){return player.power;}
bool ls_rec_player_play(void){replay_play();return player.waiting;}

/* The capture radios draw SUB-GHZ's own face, bar and tabs included. GPS
   and the metadata recorders keep their screens under one filled row: the
   same RADIO, and FILES. Keys drawn here rather than through a button bar,
   because those screens own the bar slots. */
static tui_rect files_key;
static void recorder_draw(tui_surface *sf,tui_rect a) {
    source_bar=files_key=tui_rect_make(0,0,0,0);
    ls_scr_subghz_host(recorder_sources,replay_browse);
    if(a.w<24 || a.h<12) { ls_panel_notice(sf,a,NULL,"Enlarge pane",""); return; }
    if(!recorder_csv() && !gps_view) {
        recorder_child()->draw(sf,a);
        snprintf(recorder_hint,sizeof(recorder_hint),"%s",recorder_child()->hint?recorder_child()->hint:"");
    } else {
        snprintf(recorder_hint,sizeof(recorder_hint),gps_view?"R radio  T GPS track  M map  G files":"R radio  C CSV  V sensors  G files");
        const int h=ls_tui_is_wide()?3:5;
        ls_btn_t source=ls_rsel_button(LS_RSEL_REC);
        if(recorder_mesh) source.value="MESH";
        source.dim=recorder_busy();
        char cap[40];
        snprintf(cap,sizeof(cap),"RADIO %s",source.value?source.value:"");
        source_bar=tui_rect_make(a.x,a.y,a.w*2/3-1,h);
        files_key=tui_rect_make(a.x+a.w*2/3,a.y,a.w-a.w*2/3,h);
        ls_freq_key_draw(sf,source_bar,cap,0,source.dim?TUI_WHITE:TUI_CYAN,false);
        ls_freq_key_draw(sf,files_key,"FILES",0,TUI_YELLOW,false);
        a.y+=h; a.h-=h;
        recorder_child()->draw(sf,a);
    }
    if(recorder_notice[0] && esp_timer_get_time()<recorder_notice_until) {
        tui_fill(sf,tui_rect_make(a.x,a.y+a.h-1,a.w,1),' ',ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK)));
        tui_put_str(sf,a,a.x,a.y+a.h-1,recorder_notice,ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED|TUI_BRIGHT,TUI_BLACK)));
    }
}
static bool recorder_key(ls_tk_t k,char c) {
    ls_scr_subghz_host(recorder_sources,replay_browse);
    /* R is RADIO here as everywhere, and U opens it too. The GPS track this
       view embeds is R on its own screen; here it is T. */
    if(k==LS_TK_CHAR && (c=='r'||c=='R'||c=='u'||c=='U')){recorder_sources();return true;}
    if((recorder_csv() || gps_view) && k==LS_TK_CHAR && (c=='g'||c=='G')){replay_browse();return true;}
    if(gps_view && k==LS_TK_CHAR && (c=='t'||c=='T'))return recorder_child()->key(k,'r');
    return recorder_child()->key(k,c);
}
static bool recorder_touch(int x,int y) {
    ls_scr_subghz_host(recorder_sources,replay_browse);
    if(tui_rect_contains(source_bar,x,y)){recorder_sources();return true;}
    if(tui_rect_contains(files_key,x,y)){replay_browse();return true;}
    return recorder_child()->touch(x,y);
}
/* The level meter and ARM, for SUB-GHZ to show as RECORD's full view. */
void ls_rec_tools_enter(void){if(!lr_raw())ls_tui_radio_want("REC");on_enter();}
void ls_rec_tools_draw(tui_surface *sf,tui_rect a)
{
    if(!lr_raw()){draw(sf,a);return;}
    char result[112],freq[64],packet[64];bool busy=rec_watch_iq_status(result,sizeof(result));
    LS_SNPRINTF(t_scr_rec_4f_mhz_iq16le_125, freq,sizeof(freq),"%.4f MHz / IQ16LE / 125 kS/s / AGC",rec_get_freq()/1e6);
    /* a decoded packet says more than the file name it was saved under */
    if(!busy && !iq_notice[0] && rec_watch_iq_packet(packet+4,sizeof(packet)-4)) {memcpy(packet,"FSK ",4);snprintf(result,sizeof(result),"%s",packet);}
    ls_panel_notice(sf,a,"LR2021 RAW I/Q",freq,iq_notice[0]?iq_notice:result[0]?result:"ARM: waits for signal, saves up to 262 ms to SD");
    draw_button(sf,tui_rect_make(a.x,a.y+a.h-REC_BTN_H,a.w,REC_BTN_H),busy);
}
bool ls_rec_tools_key(ls_tk_t k,char c){return key(k,c);}
bool ls_rec_tools_touch(int x,int y){return touch(x,y);}
/* Whether a cell is on ARM: SUB-GHZ arms through its own RECORD so its
   banner knows a recording is running. */
bool ls_rec_tools_button_hit(int x,int y)
{ return s_btn.w>0 && x>=s_btn.x && x<s_btn.x+s_btn.w && y>=s_btn.y && y<s_btn.y+s_btn.h; }

/* The recorder, full size: SUB-GHZ's RECORD view. With REC registered (the
   bench's fixtures still host it), through REC; otherwise SUB-GHZ itself. */
void ls_scr_rec_tools(void) {
    int index=ls_tui_screen_index_of(&ls_scr_rec);
    recorder_radio=LS_RSEL_SDR_RTL;recorder_loaded=true;recorder_mesh=false;gps_view=false;
    if(index<0){ls_scr_subghz_open(2);return;}
    ls_scr_subghz_show(2);
    pending_page=2;
    ls_tui_screen_show(index);
}

const ls_tui_screen_t ls_scr_rec = {
    /* Opening the universal hub must not seize the SDR from another app. */
    .radio = NULL,
    .name = "REC",
    .hint = recorder_hint,
    .enter = recorder_enter,
    .leave = recorder_leave,
    .draw = recorder_draw,
    .key = recorder_key,
    .touch = recorder_touch,
};
