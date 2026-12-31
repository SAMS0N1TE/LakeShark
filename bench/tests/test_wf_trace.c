/* The spectrum over the waterfall, read back from the panel's own pixels: a
   signal stands in the same pixel columns in both, and the scale holds still. */
#include "ls_test.h"
#include "ls_panel.h"
#include "ls_tui.h"
#include "ls_tui_ui.h"
#include "ls_tui_screen.h"
#include "ls_waterfall.h"
#include "ls_options.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>

static uint16_t fb[568 * 1232];
static int width, height;
static bool turned;


bool ls_tui_is_wide(void) { return turned; }
bool ls_tui_keyboard_mode(void) { return false; }
bool ls_panel_fb(ls_panel_fb_t *out)
{
    *out = (ls_panel_fb_t){ .pixels = fb, .width = width, .height = height };
    return true;
}
void ls_panel_fb_present(void) { }
void ls_panel_fb_present_rows(int y0, int y1) { (void)y0; (void)y1; }

/* No finger, no menu and nothing saved. */
void ls_opt_open(const ls_opt_ctx_t *ctx) { (void)ctx; }
unsigned ls_tui_input_mods(void) { return 0; }
int  ls_tui_screen_current(void) { return 0; }
void ls_tui_touch_claim(void) { }
uint32_t ls_tui_touch_drags(int *x0, int *y0, int *x, int *y) { *x0 = *y0 = *x = *y = 0; return 0; }
unsigned ls_tui_touch_pair(int xy[4]) { memset(xy, 0, 4 * sizeof(*xy)); return 0; }
bool ls_tui_touch_px(int *x, int *y, int *x0, int *y0, bool *fresh)
{ (void)x; (void)y; (void)x0; (void)y0; (void)fresh; return false; }
uint32_t settings_get_waterfall(uint32_t fallback) { return fallback; }
void settings_set_waterfall(uint32_t value) { (void)value; }

static const struct { const char *name; int w, h; bool square, turned; } GLASS[] = {
    { "AMOLED", 568, 1232, false, false }, { "TFT", 540, 1168, false, false },
    { "M5", 480, 480, true, false }, { "sideways", 568, 1232, false, true },
};
enum { GLASSES = sizeof(GLASS) / sizeof(*GLASS), BINS = LS_WF_BINS_MAX };

static tui_surface *sf;
static tui_rect plot, fall;
static int cw, ch, ox, oy;

static void open_glass(int g)
{
    width = GLASS[g].w; height = GLASS[g].h; turned = GLASS[g].turned;
    ls_btn_deck_set(GLASS[g].square);
    ls_tui_set_corner_radius(0);
    ls_tui_set_edge(4, 4);
    ls_tui_set_rotation_cw(true);
    LS_CHECK(turned ? ls_tui_begin(height, width) : ls_tui_begin(width, height));
    sf = ls_tui_surface();
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    ls_tui_inset(&ox, &oy);
    ls_wf_cfg_t cfg = *ls_wf_cfg();
    cfg.grain = LS_WF_GRAIN_PIXEL; cfg.split_pct = 25; cfg.palette = LS_WF_PAL_HEAT;
    cfg.avg = 1; cfg.decim = 1; cfg.range = 16; cfg.ref = 0; cfg.peak_hold = false; cfg.paused = false;
    ls_wf_cfg_set(&cfg);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_LORA, "TEST");
}

static int show(void)
{
    tui_frame_begin(sf);
    const ls_wf_header_t header = { 0 };
    plot = ls_wf_draw_live(sf, tui_rect_make(0, 1, sf->w, sf->h - 1), &header, false);
    const int cells = ls_tui_present();
    LS_CHECK(ls_tui_image_now(&fall, NULL, NULL, NULL, NULL));
    LS_CHECK(fall.x == plot.x && fall.w == plot.w && fall.y > plot.y);
    return cells;
}

static void push(const float *bins, bool scaled)
{
    const ls_wf_feed_t f = { .center_hz = 915000000, .span_hz = 26000000, .floor_db = -100, .top_db = 0,
                             .live = true, .scaled = scaled, .dark = scaled ? 40 : 0, .period_ms = 100 };
    ls_wf_push(LS_WF_OWNER_LORA, bins, BINS, &f);
    ls_shim_time_advance(100000);
}

/* Pixel x, y of the plot, from its left end and its first line. */
static uint16_t at(int x, int y)
{
    x += ox + plot.x * cw;
    y += oy + plot.y * ch;
    return turned ? fb[(height - 1 - x) * width + y] : fb[y * width + x];
}

/* The trace's height in a column, in lines from the top; labels left out. */
static int trace(int x)
{
    const int h = (fall.y - plot.y) * ch;
    for (int y = 0; y < h; y++) {
        const uint8_t face = sf->back[(plot.y + y / ch) * sf->w + plot.x + x / cw].face;
        LS_CHECK(face == TUI_PLOT || face == TUI_PLOT_TEXT);
        if (face == TUI_PLOT && y % ch != ch / 2 && at(x, y)) return y;
    }
    return h;
}
static bool lit(int x)
{
    const uint16_t floor = at(plot.w * cw / 2, (fall.y - plot.y) * ch);
    return at(x, (fall.y - plot.y) * ch) != floor;
}

LS_CASE(a_tone_is_in_the_same_pixel_column_in_trace_and_waterfall)
{
    static float bins[BINS];
    for (int g = 0; g < GLASSES; g++) {
        open_glass(g);
        const int w0[] = { 3, 101, 222, 417, 638, 639 };
        for (size_t t = 0; t < sizeof(w0) / sizeof(*w0); t++) {
            for (int i = 0; i < BINS; i++) bins[i] = .1f;
            bins[w0[t]] = .9f;
            for (int i = 0; i < 40; i++) push(bins, true);
            show();
            const int w = plot.w * cw;
            int peak = 1 << 20, hits = 0;
            for (int x = 0; x < w; x++) { const int y = trace(x); if (y < peak) peak = y; }
            for (int x = 0; x < w; x++) {
                const bool top = trace(x) == peak;
                LS_CHECK_MSG(top == lit(x), "%s: bin %d, column %d of %d: trace %d, waterfall %d",
                             GLASS[g].name, w0[t], x, w, top, lit(x));
                hits += top;
                if (top) LS_CHECK_MSG(abs((2 * x + 1) * BINS - (2 * w0[t] + 1) * w) <= 2 * (w > BINS ? w : BINS),
                                      "%s: bin %d is in column %d", GLASS[g].name, w0[t], x);
            }
            LS_CHECK_MSG(hits >= 1 && hits <= (w + BINS - 1) / BINS, "%s: %d columns", GLASS[g].name, hits);
        }
        ls_tui_end();
    }
}

LS_CASE(two_tones_three_bins_apart_are_two_peaks)
{
    static float bins[BINS];
    for (int g = 0; g < GLASSES; g++) {
        open_glass(g);
        for (int b = 200; b < 230; b++) {
            for (int i = 0; i < BINS; i++) bins[i] = .1f;
            bins[b] = bins[b + 3] = .9f;
            for (int i = 0; i < 40; i++) push(bins, true);
            show();
            const int w = plot.w * cw, h = (fall.y - plot.y) * ch;
            int peak = h, first = -1, last = -1, low = 0;
            for (int x = 0; x < w; x++) { const int y = trace(x); if (y < peak) peak = y; }
            for (int x = 0; x < w; x++) if (trace(x) == peak) { if (first < 0) first = x; last = x; }
            for (int x = first; x <= last; x++) if (trace(x) > low) low = trace(x);
            LS_CHECK_MSG(low - peak > h / 4, "%s: bins %d and %d, columns %d to %d, dip %d of %d",
                         GLASS[g].name, b, b + 3, first, last, low - peak, h);
        }
        ls_tui_end();
    }
}

LS_CASE(the_trace_begins_at_the_left_edge_and_a_still_picture_paints_nothing)
{
    static float bins[BINS];
    for (int g = 0; g < GLASSES; g++) {
        open_glass(g);
        for (int i = 0; i < BINS; i++) bins[i] = .12f + (rand() % 100) / 2500.f;
        for (int i = 0; i < 40; i++) push(bins, true);
        show();
        const int w = plot.w * cw, h = (fall.y - plot.y) * ch;
        for (int x = 0; x < w; x++) LS_CHECK_MSG(trace(x) < h, "%s: nothing in column %d", GLASS[g].name, x);
        /* The numbers stand clear of the line over the plot. */
        for (int x = 0; x < plot.w; x++) LS_CHECK(sf->back[plot.y * sf->w + plot.x + x].face == TUI_PLOT);
        LS_EQ_INT(0, show());
        /* A new row of noise moves the line, not the ground over it. */
        for (int i = 0; i < BINS; i++) bins[i] = .12f + (rand() % 100) / 2500.f;
        push(bins, true);
        const int cells = show(), all = plot.w * (fall.y - plot.y);
        LS_CHECK_MSG(cells < all * 3 / 4, "%s: %d of %d cells", GLASS[g].name, cells, all);
        ls_tui_end();
    }
}

/* Bursts as wide as the picture on every third row, as Wi-Fi is on the C6. */
LS_CASE(the_floor_holds_still_between_wide_bursts)
{
    static float bins[BINS];
    open_glass(0);
    ls_wf_stats_t st;
    int lo = 0, hi = 0;
    for (int r = 0; r < 200; r++) {
        for (int i = 0; i < BINS; i++) bins[i] = .1f + (rand() % 100) / 2000.f + (r % 3 ? 0 : .35f);
        push(bins, false);
        ls_wf_stats(&st);
        if (r < 60) { lo = st.scale_lo; hi = st.scale_hi; continue; }
        LS_CHECK_MSG(abs(st.scale_lo - lo) <= 4 && abs(st.scale_hi - hi) <= 6, "row %d: %d..%d was %d..%d",
                     r, st.scale_lo, st.scale_hi, lo, hi);
        if (r % 3) LS_CHECK_MSG(st.level_hist[0] + st.level_hist[1] > BINS * 9 / 10, "row %d: %d dark", r, st.level_hist[0]);
        else LS_CHECK(st.level_lo >= 3);
    }
    ls_tui_end();
}

static int light(uint16_t c) { return (c >> 11) * 255 / 31 * 3 + (c >> 5 & 63) * 255 / 63 * 6 + (c & 31) * 255 / 31; }

/* What a level over the noise looks like: the noise nearly black, 6 dB more
   plain to see, 20 dB more bright, also beside a signal of 50 dB. */
LS_CASE(six_decibels_show_and_twenty_are_bright)
{
    static float bins[BINS];
    const int x6 = 150, x20 = 300, x50 = 450;
    open_glass(0);
    for (int smooth = 0; smooth < 2; smooth++) for (int strong = 0; strong < 2; strong++) for (int scaled = 0; scaled < 2; scaled++) {
        ls_wf_cfg_t cfg = *ls_wf_cfg();
        cfg.grain = smooth ? LS_WF_GRAIN_SMOOTH : LS_WF_GRAIN_PIXEL;
        ls_wf_cfg_set(&cfg);
        for (int r = 0; r < 60; r++) {
            /* 100 dB over the row; the noise is even over 6 dB. */
            for (int i = 0; i < BINS; i++) bins[i] = .20f + (rand() % 100) * .0006f;
            for (int k = 0; k < 6; k++) {
                bins[x6 + k] = .29f; bins[x20 + k] = .43f;
                if (strong) bins[x50 + k] = .73f;
            }
            const ls_wf_feed_t f = { .center_hz = 915000000u, .span_hz = 1000000u, .floor_db = -120, .top_db = -20,
                .live = true, .period_ms = 100, .scaled = scaled, .dark = scaled ? 56 : 0 };
            ls_shim_time_advance(100000);
            ls_wf_push(LS_WF_OWNER_LORA, bins, BINS, &f);
        }
        show();
        const int w = plot.w * cw, y = (fall.y - plot.y) * ch + 20;
        #define AT(bin) light(at(((bin) * 2 + 6) * w / (2 * BINS), y))
        long ground = 0; int n = 0;
        for (int b = 0; b < 140; b++, n++) ground += AT(b);
        ground /= n;
        const int six = AT(x6), twenty = AT(x20);
        LS_CHECK_MSG(ground < 200 && six > 500 && six > 3 * ground && twenty > 1200,
                     "smooth %d strong %d scaled %d: noise %ld, 6 dB %d, 20 dB %d of 2550", smooth, strong, scaled, ground, six, twenty);
    }
    ls_tui_end();
}
