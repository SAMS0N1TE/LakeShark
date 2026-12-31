#include "fm_band.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apps/fm/fm_hf.h"
#include "apps/fm/fm_spectrum.h"
#include "lr_iq_spectrum.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "../../ls_braille.h"
#include "../../ls_i18n.h"
#include "../../ls_pixel_wf.h"
#include "../../ls_text.h"
#include "../../ls_theme.h"
#include "../../ls_scope.h"
#include "apps/fm/fm_pan.h"
#include "../../ls_tui_ui.h"
#include "../../ls_waterfall.h"
#include "../../ls_wf_source.h"

#define BINS   FM_SPECTRUM_BINS
#define ROWS   320              /* the tallest picture a panel gives it */
#define ROW_MS 110              /* one line of the waterfall */
#define A(c)   TUI_ATTR((c), TUI_BLACK)
#define B(c)   TUI_ATTR((c) | TUI_BRIGHT, TUI_BLACK)

/* All of it PSRAM: internal RAM is the DMA pool. */
EXT_RAM_BSS_ATTR static struct { uint32_t centre, span; uint8_t v[BINS]; } s_row[ROWS];
EXT_RAM_BSS_ATTR static float s_read[BINS], s_live[BINS], s_max[BINS];
EXT_RAM_BSS_ATTR static ls_pwf_t s_pic;
EXT_RAM_BSS_ATTR static uint8_t s_hist[FM_BAND_SLOTS];

static int s_head = -1, s_filled;          /* rows held, newest at s_head */
static uint32_t s_total, s_drawn;          /* rows ever, rows in the picture */
static uint32_t s_seq, s_centre, s_full;   /* the newest reading: number, middle, span */
static uint32_t s_seen_ms, s_row_ms;
static bool s_have;                        /* s_live is of s_centre and s_full */
static float s_lo = 0.2f, s_hi = 0.6f;     /* the scale on show */
static float s_pic_lo, s_pic_hi;
static unsigned s_div = 4;                 /* the source's span over this */
static uint32_t s_asked_hz; static unsigned s_asked_div;
static uint32_t s_pic_centre, s_pic_span;  /* what the picture was drawn for */
static uint32_t s_src_span = 256000;       /* the radio's own span */

static tui_rect s_plot, s_hills, s_fall, s_level;  /* as last drawn */
static uint32_t s_view, s_span;            /* the middle and width on show */

/* The finger: what it took hold of, decided where it went down. */
enum { H_NONE, H_OTHER, H_BAND, H_LO, H_HI, H_GATE };
static uint8_t s_held;
static bool s_moved;
static int s_now_x;
static ls_scope_t scope;
static tui_rect arrow;
void fm_band_confirmed(void) { scope.mark = 0; scope.offset = 0; }
uint32_t fm_band_pending(void) { return scope.mark ? scope.mark : arrow.h ? scope.dial : 0; }
static int64_t s_lift_us;

static uint32_t ms_now(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ------------------------------------------------------------ the source -- */

uint32_t fm_band_span(void) { return s_src_span / s_div; }
bool fm_band_span_can(int d) { return d < 0 ? s_div < 32 : s_div > 1; }
void fm_band_span_step(int d)
{
    if (fm_band_span_can(d)) s_div = d < 0 ? s_div * 2 : s_div / 2;
}
void fm_band_span_for(int rx)
{
    s_div = rx == FM_RX_WFM ? 1 : rx == FM_RX_NFM ? 2 : rx == FM_RX_AM || rx == FM_RX_SAM ? 4
          : rx == FM_RX_CW ? 16 : rx < 0 ? 1 : 8;
}

/* The newest reading, from the radio in use. The SDR's zoom is computed from
   the IQ, so a narrow span has finer bins, and the LR2021's too. */
static bool read_row(const fm_band_rx_t *rx, uint32_t now, uint32_t *centre, uint32_t *span, uint32_t *seq)
{
    if (rx->lr) {
        ls_wf_source_select(LS_WF_SRC_FM);
        const uint32_t at = scope.offset ? 0 : rx->dial_hz;
        if (lr_spec_zoom_factor() != s_div || (s_div > 1 && s_asked_hz != at)) {
            (void)lr_spec_zoom(s_div, at);
            s_asked_hz = at;
        }
        ls_wf_source_pump();
        if (!ls_wf_newest(s_read, BINS, centre, span, seq)) return false;
        s_src_span = *span > 125000 ? *span : 125000;   /* the wide tap has no closer look */
        return true;
    }
    fm_spectrum_enable(true);
    uint32_t zoom_center = scope.offset ? 0 : rx->dial_hz;
    if (s_asked_div != s_div || (s_div > 1 && s_asked_hz != zoom_center) ||
        fm_spectrum_zoom_factor() != s_div) {
        fm_spectrum_zoom(s_div, zoom_center);
        s_asked_div = s_div; s_asked_hz = zoom_center;
    }
    fm_spectrum_snapshot_t snap;
    if (!fm_spectrum_read(s_read, BINS, now, &snap) || !snap.span_hz) return false;
    *centre = snap.center_hz; *span = snap.span_hz; *seq = snap.sequence;
    s_src_span = snap.span_hz * s_div;
    return true;
}

/* The floor is where most of the band sits; the top is the loudest lately. */
static void rescale(void)
{
    uint16_t count[64] = {0};
    float top = 0;
    for (int i = 0; i < BINS; i++) {
        count[(int)(s_live[i] * 63.0f)]++;
        if (s_live[i] > top) top = s_live[i];
    }
    int sum = 0, at = 0;
    while (at < 63 && (sum += count[at]) < BINS / 3) at++;
    const float floor_v = (float)at / 63.0f - 0.03f;
    if (top < floor_v + 0.22f) top = floor_v + 0.22f;
    s_lo += (floor_v - s_lo) * 0.15f;
    s_hi += (top - s_hi) * (top > s_hi ? 0.5f : 0.02f);
}

static void take(const fm_band_rx_t *rx)
{
    if (ls_wf_cfg()->paused && s_have) return;
    const uint32_t now = ms_now();
    uint32_t centre, span, seq;
    if (!read_row(rx, now, &centre, &span, &seq)) {
        if (now - s_seen_ms > 1500) s_have = false;
        return;
    }
    if (s_have && seq == s_seq) return;
    const bool moved = !s_have || centre != s_centre || span != s_full;
    const bool first = !s_have;
    for (int i = 0; i < BINS; i++) {
        const float v = s_read[i] < 0 ? 0 : s_read[i] > 1 ? 1 : s_read[i];
        s_live[i] = moved ? v : s_live[i] + (v - s_live[i]) * 0.45f;
        s_max[i] = moved || v > s_max[i] ? v : s_max[i];
    }
    s_seq = seq; s_centre = centre; s_full = span; s_seen_ms = now; s_have = true;
    rescale();
    if (first) for (int i = 0; i < 24; i++) rescale();
    if (!moved && now - s_row_ms < ROW_MS * ls_wf_cfg()->decim) return;
    s_row_ms = now;
    s_head = (s_head + 1) % ROWS;
    if (s_filled < ROWS) s_filled++;
    s_total++;
    s_row[s_head].centre = centre; s_row[s_head].span = span;
    for (int i = 0; i < BINS; i++) {
        const uint8_t v = (uint8_t)(s_max[i] * 255.0f);
        s_row[s_head].v[i] = v ? v : 1;      /* 0 is a place nobody listened to */
        s_max[i] = 0;
    }
}

/* ------------------------------------------------------------- the picture -- */

/* One held row as the view reads it: each of the picture's bins takes the
   loudest it covers, or a blend where the row is coarser. 0 where the radio
   was not looking. */
static void row_as_seen(uint8_t *out, int r)
{
    const double per = (double)s_row[r].span / BINS;
    const double lo = (double)s_view - s_span / 2.0 - ((double)s_row[r].centre - s_row[r].span / 2.0);
    const double wide = (double)s_span / BINS;
    if (s_row[r].centre == s_view && s_row[r].span == s_span) { memcpy(out, s_row[r].v, BINS); return; }
    const uint8_t *v = s_row[r].v;
    for (int i = 0; i < BINS; i++) {
        const float a = (float)((lo + i * wide) / per), b = (float)((lo + (i + 1) * wide) / per);
        if (b <= 0 || a >= BINS) { out[i] = 0; continue; }
        if (b - a > 1.01f) {
            /* Up to b, not with the bin after it: that one is the next
               column's, and every carrier stood a column too wide. */
            int n0 = a < 0 ? 0 : (int)a, n1 = (int)b;
            uint8_t top = 0;
            do { if (v[n0] > top) top = v[n0]; } while (++n0 < n1 && n0 < BINS);
            out[i] = top;
        } else {
            const float m = (a + b) * 0.5f - 0.5f;
            int n = (int)(m < 0 ? 0 : m);
            if (n > BINS - 2) n = BINS - 2;
            const float t = m < n ? 0 : m > n + 1 ? 1 : m - n;
            out[i] = (uint8_t)(v[n] + (v[n + 1] - v[n]) * t);
        }
    }
}

/* Cells, for a panel with no picture. */
static void fall_cells(tui_surface *sf, tui_rect r)
{
    EXT_RAM_BSS_ATTR static uint8_t line[BINS];
    for (int y = 0; y < r.h && y < s_filled; y++) {
        row_as_seen(line, (s_head - y + ROWS) % ROWS);
        for (int x = 0; x < r.w; x++) {
            int l = (int)((line[x * BINS / r.w] / 255.0f - s_lo) / (s_hi - s_lo) * 15.0f);
            l = l < 0 ? 0 : l > 15 ? 15 : l;
            if (l) tui_put_char(sf, r, r.x + x, r.y + y, LS_TUI_SHADE_FULL,
                                A(ls_wf_level_colour(ls_wf_cfg()->palette, l, false)));
        }
    }
}

static void draw_fall(tui_surface *sf, tui_rect r)
{
    if (r.w < 4 || r.h < 1) return;
    ls_ink_keep(r);
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    const int h = r.h * ch;
    const bool fresh = !s_pic.img || s_pic.w != r.w * cw || s_pic.h != h;
    if (!ls_tui_has_images() || cw <= 0 || h <= 0 || h > ROWS ||
        !ls_pwf_size(&s_pic, LS_PWF_DOWN, r.w * cw, h, BINS)) { fall_cells(sf, r);
        scope_lines(sf, r, scope.dial,s_view,s_span, scope_col(scope.mark,s_view,s_span,r.w));
        return; }
    if (fresh) {
        if (s_pic.w > BINS) ls_pwf_axis_lerp(&s_pic, 0, BINS - 1);
        else ls_pwf_axis_even(&s_pic, 0, BINS - 1);
    }
    /* The colours follow the band, but only when it has really moved: a new
       table draws the whole picture again. */
    static uint8_t palette, range;
    const ls_wf_cfg_t *cfg=ls_wf_cfg();
    if (fresh || palette!=cfg->palette || range!=cfg->range || fabsf(s_lo - s_pic_lo) > 0.02f || fabsf(s_hi - s_pic_hi) > 0.05f) {
        ls_pwf_stop_t pal[8];
        palette=cfg->palette; range=cfg->range;
        s_pic_lo = s_lo; s_pic_hi = s_hi;
        ls_pwf_colours(&s_pic, pal, ls_wf_smooth_stops(ls_wf_cfg()->palette, pal),
                       s_lo * 255.0f, (s_lo+(s_hi-s_lo)*range/16.0f)*255.0f);
    }
    uint32_t due = s_total - s_drawn;
    if (fresh || s_pic_centre != s_view || s_pic_span != s_span || due > (uint32_t)h) {
        ls_pwf_clear(&s_pic);
        due = (uint32_t)(s_filled < h ? s_filled : h);
        s_pic_centre = s_view; s_pic_span = s_span;
    }
    for (int back = (int)due - 1; back >= 0; back--) {
        uint8_t *line = ls_pwf_push(&s_pic);
        if (line) row_as_seen(line, (s_head - back + ROWS) % ROWS);
    }
    s_drawn = s_total;
    scope_pixels(&s_pic, scope_col(scope.dial,s_view,s_span,s_pic.w), scope_col(scope.mark,s_view,s_span,s_pic.w));
    ls_pwf_compose(&s_pic, esp_timer_get_time(), 33000);
    ls_pwf_show(&s_pic, sf, r);
#ifdef LSSIM_AIR
    if (getenv("LSSIM_LAYOUT")) {
        int ox,oy,dx,dy;
        ls_tui_inset(&ox,&oy);
        ls_tui_geometry(NULL,NULL,&dx,&dy);
        printf("layout-live %d,%d,%d,%d %u %u %u\n",ox+r.x*dx,oy+r.y*dy,
               r.w*dx,r.h*dy,scope.dial,s_view,s_span);
    }
#endif
}

static int col_of(double hz) { return s_plot.x + fm_band_col_of(s_view, s_span, s_plot.w, hz); }

static void draw_hills(tui_surface *sf, tui_rect r, const fm_band_rx_t *rx, int e0, int e1)
{
    if (r.h < 1) return;
    const double per = (double)s_full / BINS;
    const double lo = (double)s_view - s_span / 2.0 - ((double)s_centre - s_full / 2.0);
    const int dots = r.h * 4;
    for (int x = 0; x < r.w; x++) {
        int up[2];
        for (int k = 0; k < 2; k++) {
            const double a = (lo + (2 * x + k) * (double)s_span / (2 * r.w)) / per;
            const double b = (lo + (2 * x + k + 1) * (double)s_span / (2 * r.w)) / per;
            float v = 0;
            if (b > 0 && a < BINS) {
                int n0 = a < 0 ? 0 : (int)a, n1 = (int)b;
                do { if (n0 < BINS && s_live[n0] > v) v = s_live[n0]; } while (++n0 < n1);
                up[k] = (int)((v - s_lo) / (s_hi - s_lo) * (float)dots + 0.5f);
                if (up[k] < 1) up[k] = 1;
            } else up[k] = 0;
        }
        const int c = r.x + x;
        const bool in = c >= e0 && c <= e1 && rx->hi > rx->lo;
        for (int y = 0; y < r.h; y++) {
            const int below = (r.h - 1 - y) * 4;
            int bits = 0;
            for (int k = 0; k < 2; k++) {
                const int n = up[k] - below > 4 ? 4 : up[k] - below;
                if (n > 0) bits |= ls_braille_column((unsigned)n, k);
            }
            const int third = (r.h - 1 - y) * 3 / r.h;
            const uint8_t ink = in ? B(rx->hue) : third == 2 ? B(TUI_WHITE) : third == 1 ? B(TUI_CYAN) : A(TUI_CYAN);
            if (bits) ls_braille_put(sf, r, c, r.y + y, (int16_t)(0x2800 | bits), ink);
            else if (rx->hi > rx->lo && ((c == e0 && rx->grip_lo) || (c == e1 && rx->grip_hi)))
                tui_put_char(sf, r, c, r.y + y, ':', A(rx->hue));
        }
    }
}

/* The filter on its own row: what is heard, and a grip on an edge that moves. */
static void draw_filter(tui_surface *sf, tui_rect r, int y, const fm_band_rx_t *rx, int e0, int e1)
{
    const int dial = col_of(rx->dial_hz);
    for (int x = 0; x < r.w; x++) tui_put_char(sf, r, r.x + x, y, '-', LS_ATTR_DIM);
    if (rx->hi > rx->lo) {
        for (int x = e0; x <= e1; x++) tui_put_char(sf, r, x, y, '=', B(rx->hue));
        const int n = (int)strlen(rx->mode);
        int at = (e0 + e1 + 1 - n) / 2;
        if (at - 1 <= dial && at + n >= dial) at = (e0 + dial + 1 - n) / 2;    /* clear of the dial's mark */
        if (at >= e0 + 2 && at + n <= e1 - 1 && (at > dial || at + n <= dial))
            tui_put_str(sf, r, at, y, rx->mode, TUI_ATTR(TUI_BLACK, rx->hue | TUI_BRIGHT));
    }
    tui_put_char(sf, r, dial, y, '|', B(TUI_WHITE));
    if (rx->hi <= rx->lo) return;
    const uint8_t grip = TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT);
    if (rx->grip_lo) tui_put_str(sf, r, e0 - 2, y, "<[", s_held == H_LO ? TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT) : grip);
    else tui_put_char(sf, r, e0, y, '[', B(rx->hue));
    if (rx->grip_hi) tui_put_str(sf, r, e1 + 1, y, "]>", s_held == H_HI ? TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT) : grip);
    else tui_put_char(sf, r, e1, y, ']', B(rx->hue));
}

/* Round steps, in kHz below 30 MHz as shortwave is written, else in MHz. */
static void draw_scale(tui_surface *sf, tui_rect r, int y, const fm_band_rx_t *rx)
{
    const bool khz = s_view < 30000000u;
    uint32_t step = 100;
    for (int k = 0; (uint64_t)step * r.w / s_span < 11; k++) step = k % 3 == 1 ? step / 2 * 5 : step * 2;
    const uint32_t first = (s_view - s_span / 2 + step - 1) / step * step;
    for (uint32_t hz = first; hz < s_view + s_span / 2; hz += step) {
        char t[16];
        if (khz) snprintf(t, sizeof(t), step < 1000 ? "%.1f" : "%.0f", hz / 1e3);
        else snprintf(t, sizeof(t), step < 1000 ? "%.4f" : step < 10000 ? "%.3f" : step < 100000 ? "%.2f" : "%.1f", hz / 1e6);
        const int c = col_of(hz), n = (int)strlen(t);
        if (c - n / 2 < r.x || c - n / 2 + n > r.x + r.w) continue;
        tui_put_str(sf, r, c - n / 2, y, t, hz / step * step == rx->dial_hz ? B(TUI_WHITE) : A(TUI_CYAN));
    }
    for (int i = 0; i < rx->n_marks; i++) {
        const int c = col_of(rx->marks[i].hz);
        if (c < r.x || c > r.x + r.w - 3) continue;
        char t[6];
        snprintf(t, sizeof(t), "M%u", rx->marks[i].n);
        tui_put_str(sf, r, c, y, t, TUI_ATTR(TUI_BLACK, rx->marks[i].hue | TUI_BRIGHT));
    }
}

void fm_band_draw(tui_surface *sf, tui_rect r, const fm_band_rx_t *rx)
{
    s_plot = s_hills = s_fall = tui_rect_make(0, -1, 0, 0);
    if (r.w < 20 || r.h < 4) return;
    if (rx->deaf) {
        const char *say[2] = { ls_tr(rx->deaf), ls_tr(rx->way_out) };
        for (int i = 0; i < 2; i++)
            tui_put_str(sf, r, r.x + (r.w - (int)strlen(say[i])) / 2, r.y + r.h / 2 - 1 + 2 * i, say[i], i ? A(TUI_WHITE) : B(TUI_RED));
        s_plot = r;
        s_have = false;
        ls_pwf_release(&s_pic);
        return;
    }
    /* Only a visible band can ask for the tuner. Follow also runs while
       the spectrum page owns it, to retire an earlier finger contact. */
    fm_pan_request(rx->dial_hz,scope.offset,scope.dragging);
    take(rx);
    s_span = fm_band_span();
    int64_t view = s_have ? s_centre : rx->dial_hz;
    if (s_have && s_span>s_full) s_span=s_full;
    s_view = view < s_span / 2 ? s_span / 2 : (uint32_t)view;
    const int hh = r.h >= 16 ? 6 : r.h >= 11 ? 4 : r.h >= 7 ? 3 : r.h - 2;
    s_plot = r;
    s_hills = tui_rect_make(r.x, r.y, r.w, hh + 1);
    s_fall = tui_rect_make(r.x, r.y + hh + 2, r.w, r.h - hh - 2);
    int e0 = col_of((double)rx->dial_hz + rx->lo), e1 = col_of((double)rx->dial_hz + rx->hi);
    if (e0 < r.x + 2) e0 = r.x + (rx->grip_lo ? 2 : 0);
    if (e1 > r.x + r.w - 3) e1 = r.x + r.w - 1 - (rx->grip_hi ? 2 : 0);
    if (s_have) draw_hills(sf, tui_rect_make(r.x, r.y, r.w, hh), rx, e0, e1);
    else tui_put_str(sf, r, r.x + 1, r.y + hh / 2, ls_tr(rx->lr ? "Waiting for the LoRa radio" : "Waiting for the radio"), LS_ATTR_DIM);
    draw_filter(sf, r, r.y + hh, rx, e0, e1);
    draw_scale(sf, r, r.y + hh + 1, rx);
    if (s_have) scope_lines(sf, s_hills, scope.dial,s_view,s_span,
                            scope_col(scope.mark,s_view,s_span,r.w));
    draw_fall(sf, s_fall);
    arrow=scope_arrow(sf,s_hills,rx->dial_hz,s_view,s_span,
                      scope_col(rx->dial_hz,s_centre,s_src_span,2)<0);
}

/* ------------------------------------------------------------- the history -- */

#ifndef ESP_PLATFORM
/* What the strip shows, for the host's tone test: columns of the picture, and
   dots of the hills scaled to them. */
bool ls_wf_probe_band(ls_wf_probe_t *o)
{
    if (!s_have || s_plot.h < 1 || !s_pic.img || !s_pic.filled) return false;
    *o = (ls_wf_probe_t){ .box = { s_fall.x, s_fall.y, s_fall.w, s_fall.h }, .px = s_pic.w, .bins = BINS,
                          .left = (double)s_view - s_span / 2.0, .width = s_span, .trace = -1, .fall = -1,
                          .dial = scope_col(scope.dial, s_view, s_span, s_pic.w), .dial_hz = scope.dial,
                          .mark = scope_col(scope.mark, s_view, s_span, s_pic.w), .mark_hz = scope.mark };
    float top = -1;
    int from = 0, to = 0;
    for (int i = 0; i < BINS; i++) {
        const double x = ((double)s_centre - s_full / 2.0 + (i + 0.5) * s_full / BINS - o->left) / s_span * s_pic.w;
        if (x < 0 || x >= s_pic.w) continue;
        if (s_live[i] > top) { top = s_live[i]; from = to = (int)x; }
        else if (s_live[i] == top) to = (int)x;
    }
    o->trace = (from + to) / 2; o->peak_db = (top - s_lo) / (s_hi - s_lo) * 100;
    o->noise = (int)(s_lo * 100);
    for (int k = 0; k < s_pic.filled && k < s_pic.h; k++) {
        const uint8_t *line = s_pic.hist + (size_t)((s_pic.head - k + s_pic.lines) % s_pic.lines) * s_pic.bins;
        int best = -1, a = 0, b = 0;
        for (int x = 0; x < s_pic.w; x++) {
            const int v = line[(int64_t)x * s_pic.bins / s_pic.w];
            if (!k && !v) o->gaps++;
            if (v > best) { best = v; a = b = x; } else if (v == best && b == x - 1) b = x;
        }
        if (!k) o->fall = (a + b) / 2;
        o->lines++;
        if (abs((a + b) / 2 - o->fall) > 2 + 2 * s_pic.w / BINS) o->stray++;
    }
    return true;
}
#endif

static uint32_t s_slot;          /* the slot now being filled, counted from boot */
void fm_band_level(float v, bool valid)
{
    const uint32_t slot = ms_now() / FM_BAND_SLOT_MS;
    if (slot != s_slot || !s_slot) {
        /* Slots nobody measured are blank, and so is the first ever look. */
        uint32_t gone = s_slot ? slot - s_slot : FM_BAND_SLOTS;
        if (gone > FM_BAND_SLOTS) gone = FM_BAND_SLOTS;
        for (uint32_t i = 0; i < gone; i++) s_hist[(slot - i) % FM_BAND_SLOTS] = FM_BAND_NO_SLOT;
        s_slot = slot;
    }
    if (!valid) return;
    const uint8_t b = (uint8_t)((v < 0 ? 0 : v > 1 ? 1 : v) * 200.0f);
    uint8_t *h = &s_hist[slot % FM_BAND_SLOTS];
    if (*h == FM_BAND_NO_SLOT || b > *h) *h = b;
}

static uint32_t s_look_s = 120;
void fm_band_history(tui_surface *sf, tui_rect r, uint8_t hue, bool has_gate, float gate, const char *gate_word)
{
    s_level = tui_rect_make(0, -1, 0, 0);
    if (r.w < 24 || r.h < 3) return;
    const int gh = r.h - 1, dots = gh * 4, n = 2 * r.w;
    const uint32_t slots = s_look_s * 1000u / FM_BAND_SLOT_MS;
    s_level = tui_rect_make(r.x, r.y, r.w, gh);
    const int gate_dot = has_gate ? (int)(gate * dots + 0.5f) : -1;
    int gy = r.y + gh - 1 - (gate_dot > 0 ? (gate_dot - 1) / 4 : 0);
    for (int x = 0; x < r.w; x++) {
        int up[2] = {0, 0};
        bool over = false;
        for (int k = 0; k < 2; k++) {
            const int i = 2 * x + k;
            const uint32_t b = slots * (uint32_t)(n - 1 - i) / (uint32_t)n, a = slots * (uint32_t)(n - i) / (uint32_t)n;
            int top = -1;
            for (uint32_t s = b; s < (a > b ? a : b + 1) && s < FM_BAND_SLOTS && s <= s_slot; s++) {
                const uint8_t v = s_hist[(s_slot - s) % FM_BAND_SLOTS];
                if (v != FM_BAND_NO_SLOT && v > top) top = v;
            }
            if (top < 0) continue;
            up[k] = 1 + (int)(top / 200.0f * (float)(dots - 1) + 0.5f);
            if (has_gate ? up[k] > gate_dot : top > 60) over = true;
        }
        for (int y = 0; y < gh; y++) {
            const int below = (gh - 1 - y) * 4;
            int bits = 0;
            for (int k = 0; k < 2; k++) {
                const int v = up[k] - below > 4 ? 4 : up[k] - below;
                if (v > 0) bits |= ls_braille_column((unsigned)v, k);
            }
            if (bits) ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | bits), over ? B(hue) : A(TUI_BLUE));
            else if (has_gate && r.y + y == gy) tui_put_char(sf, r, r.x + x, r.y + y, '-', A(TUI_YELLOW));
        }
    }
    if (has_gate) {
        char t[24];
        snprintf(t, sizeof(t), "SQL %s", gate_word);
        tui_put_str(sf, r, r.x + r.w - (int)strlen(t), gy, t,
                    TUI_ATTR(TUI_BLACK, (s_held == H_GATE ? TUI_WHITE : TUI_YELLOW) | TUI_BRIGHT));
    }
    const int fy = r.y + gh;
    for (int x = 0; x < r.w; x++) tui_put_char(sf, r, r.x + x, fy, x % 6 ? '-' : '+', LS_ATTR_DIM);
    tui_put_str(sf, r, r.x, fy, ls_tr(s_look_s == 120 ? "2 min ago " : "8 min ago "), A(TUI_CYAN));
    tui_put_str(sf, r, r.x + r.w - 4, fy, ls_tr(" now"), A(TUI_CYAN));
}

/* ------------------------------------------------------------- the finger -- */

static float gate_at(int row_y_px)
{
    int ch = 0;
    ls_tui_geometry(NULL, NULL, NULL, &ch);
    if (ch <= 0) ch = 17;
    const float f = 1.0f - ((float)row_y_px / ch - s_level.y) / (float)(s_level.h ? s_level.h : 1);
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* What is under the finger. An edge within three columns of it is the edge;
   where both are, the side of the dial it is on decides. */
static uint8_t hold_of(const fm_band_rx_t *rx, int c, int r)
{
    if (s_level.h > 0 && tui_rect_contains(s_level, c, r)) return H_GATE;
    if (s_plot.h <= 0 || !tui_rect_contains(s_plot, c, r)) return H_OTHER;
    if (rx->deaf) return H_OTHER;
    if (rx->hi > rx->lo && r == s_hills.y + s_hills.h - 1) {
        int e0 = col_of((double)rx->dial_hz + rx->lo), e1 = col_of((double)rx->dial_hz + rx->hi);
        const int d0 = rx->grip_lo ? (c > e0 ? c - e0 : e0 - c) : 99, d1 = rx->grip_hi ? (c > e1 ? c - e1 : e1 - c) : 99;
        if (d0 <= 3 || d1 <= 3) return d0 < d1 ? H_LO : H_HI;
    }
    return H_BAND;
}

fm_band_act_t fm_band_follow(const fm_band_rx_t *rx)
{
    fm_band_act_t a = { FM_BAND_NONE, 0, 0, false };
    int sc, sr, c, r, py = 0;
    tui_rect hit = s_plot;
    if (hit.y + hit.h > rx->bottom) hit.h = rx->bottom - hit.y;
    if (!s_have || rx->deaf) hit.h = 0;
    if (ls_tui_touch_held(&sc, &sr, &c, &r)) {
        if (sr>=rx->bottom) { s_held=H_OTHER; hit.h=0; }
        else if (hold_of(rx, sc, sr) != H_BAND) hit.h = 0;
    }
    if (s_held==H_LO || s_held==H_HI || s_held==H_GATE) hit.h=0;
    const int zoom = scope_follow(&scope, hit, rx->dial_hz, s_span, 1766000000);
    if (zoom) fm_band_span_step(-zoom);
    if (!ls_tui_touch_held(&sc, &sr, &c, &r)) {
        const uint8_t was = s_held;
        const bool moved = s_moved;
        s_held = H_NONE; s_moved = false;
        if (!moved || was <= H_BAND) return a;
        s_lift_us = esp_timer_get_time();
        a.done = true;
        a.did = was == H_GATE ? FM_BAND_GATE : FM_BAND_EDGE;
        return a;
    }
    if (s_held == H_NONE) {
        s_held = hold_of(rx, sc, sr);
        s_now_x = sc; s_moved = false;
    }
    if (s_held <= H_BAND) return a;
    if (s_held == H_GATE) {
        if (r == sr && !s_moved) return a;
        s_moved = true;
        a.did = FM_BAND_GATE;
        a.level = gate_at(ls_tui_touch_px(NULL, &py, NULL, NULL, NULL) ? py : 0);
        return a;
    }
    if (c == s_now_x) return a;
    s_now_x = c; s_moved = true;
    a.did = FM_BAND_EDGE;
    a.hz = (int32_t)((int64_t)fm_band_hz_at(s_view, s_span, s_plot.w, c - s_plot.x) - (int64_t)rx->dial_hz);
    return a;
}

fm_band_act_t fm_band_touch(const fm_band_rx_t *rx, int col, int row)
{
    fm_band_act_t a = { FM_BAND_NONE, 0, 0, true };
    if (scope_return(&scope,arrow,col,row)) return a;
    /* A drag that ends within a tap's reach of its start also comes up as one. */
    if (s_lift_us && esp_timer_get_time() - s_lift_us < 250000) return a;
    if (s_level.h > 0 && tui_rect_contains(s_level, col, row)) { s_look_s = s_look_s == 120 ? 480 : 120; return a; }
    if (s_plot.h <= 0 || !tui_rect_contains(s_plot, col, row)) return a;
    a.did = FM_BAND_TUNE;
    for (int i = 0; i < rx->n_marks; i++) {
        const int d = col_of(rx->marks[i].hz) - col;
        if (d >= -2 && d <= 2) { a.hz = (int32_t)(scope.mark = rx->marks[i].hz); return a; }
    }
    a.hz = (int32_t)scope_pick(s_view, s_span, s_plot.w, col - s_plot.x, rx->dial_hz, rx->snap_hz);
    scope.mark = a.hz;
    return a;
}

void fm_band_release(void)
{
    scope = (ls_scope_t){0};
    s_plot = s_hills = s_fall = s_level = tui_rect_make(0, -1, 0, 0);
    s_held = H_NONE; s_moved = false;
    if (!s_pic.img) return;
    ls_pwf_release(&s_pic);
    ls_pwf_free(&s_pic);
    if (fm_spectrum_zoom_factor() != 1) fm_spectrum_zoom(1, 0);
    if (lr_spec_zoom_factor() != 1) lr_spec_zoom(1, 0);
    s_asked_div = 0;
    s_have = false;
}
