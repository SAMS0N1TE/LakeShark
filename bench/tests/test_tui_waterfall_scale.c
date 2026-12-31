/* LS_TEST_SOURCES: ls_waterfall.c alone */

#include "ls_test.h"
#include "ls_waterfall.h"
#include "ls_tui_screen.h"
#include "ls_theme.h"

#include <math.h>
#include <string.h>

bool ls_tui_is_wide(void) { return true; }
bool ls_tui_keyboard_mode(void) { return false; }
/* The waterfall asks the blitter which way round the ground is, and
   the blitter is not linked here. Dark, the way every theme but one is. */
bool ls_tui_daylight(void) { return false; }

/* The light twins of the four scales, held to the real Daylight palette. */

static double lum565(uint16_t c)
{
    const double ch[3] = { ((c >> 11) & 0x1F) / 31.0,
                           ((c >> 5)  & 0x3F) / 63.0,
                           ( c        & 0x1F) / 31.0 };
    double l[3];
    for (int i = 0; i < 3; i++)
        l[i] = ch[i] <= 0.03928 ? ch[i] / 12.92
                                : pow((ch[i] + 0.055) / 1.055, 2.4);
    return 0.2126 * l[0] + 0.7152 * l[1] + 0.0722 * l[2];
}

LS_CASE(the_daylight_scales_run_from_the_ground_to_the_ink)
{
    const uint16_t *pal = ls_theme_daylight.palette;
    for (int p = 0; p < LS_WF_PAL__COUNT; p++) {
        LS_EQ_INT(TUI_BLACK, ls_wf_level_colour(p, 0, true));
        LS_EQ_INT(TUI_BLACK | TUI_BRIGHT, ls_wf_level_colour(p, 1, true));
        LS_EQ_INT(TUI_WHITE | TUI_BRIGHT, ls_wf_level_colour(p, 15, true));

        double prev = lum565(pal[ls_wf_level_colour(p, 0, true) & 0x0F]);
        for (int lvl = 1; lvl < 16; lvl++) {
            const double l = lum565(pal[ls_wf_level_colour(p, lvl, true) & 0x0F]);
            LS_CHECK_MSG(l <= prev,
                         "scale %d: level %d is lighter on white than level %d "
                         "(%.3f against %.3f)", p, lvl, lvl - 1, l, prev);
            prev = l;
        }
    }
}

LS_CASE(the_dark_scales_are_what_they_were)
{

    for (int p = 0; p < LS_WF_PAL__COUNT; p++) {
        LS_EQ_INT(TUI_BLACK, ls_wf_level_colour(p, 0, false));
        LS_CHECK(ls_wf_level_colour(p, 1, false) != (TUI_BLACK | TUI_BRIGHT));
        LS_EQ_INT(TUI_WHITE | TUI_BRIGHT, ls_wf_level_colour(p, 15, false));
    }
    /* HEAT, the default, pinned whole. */
    static const uint8_t HEAT[16] = {
        TUI_BLACK, TUI_BLUE, TUI_BLUE, TUI_BLUE | TUI_BRIGHT,
        TUI_BLUE | TUI_BRIGHT, TUI_CYAN, TUI_CYAN, TUI_CYAN | TUI_BRIGHT,
        TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_YELLOW,
        TUI_YELLOW | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT,
        TUI_RED | TUI_BRIGHT, TUI_RED | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT };
    for (int l = 0; l < 16; l++)
        LS_EQ_INT(HEAT[l], ls_wf_level_colour(LS_WF_PAL_HEAT, l, false));

    LS_EQ_INT(HEAT[7], ls_wf_level_colour(99, 7, false));
}

static const ls_wf_feed_t FEED = {
    .center_hz = 851012500u, .span_hz = 240000u,
    .floor_db = -85.0f, .top_db = -20.0f, .live = true, .note = NULL,
};

static void band(float *out, int n, int carrier_bin)
{
    for (int i = 0; i < n; i++) {

        const int p = i % 32;
        const float ripple = (p < 16) ? (float)p / 16.0f
                                      : (float)(32 - p) / 16.0f;
        out[i] = 0.045f + 0.035f * ripple;
        if (carrier_bin >= 0 && i > carrier_bin - 3 && i < carrier_bin + 3)
            out[i] = 0.80f;
    }
}

static void feed(int n, int rows, int carrier_bin)
{
    float bins[LS_WF_BINS_MAX];
    band(bins, n, carrier_bin);
    for (int r = 0; r < rows; r++) ls_wf_push(LS_WF_OWNER_P25, bins, n, &FEED);
}

static tui_cell g_back[64 * 24], g_front[64 * 24];

LS_CASE(live_header_keeps_the_dial_when_the_visible_band_moves)
{
    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_USER, "APP");
    ls_wf_feed_t f = FEED;
    f.center_hz = 2456700000u;
    float bins[64];
    band(bins, 64, 32);
    const ls_wf_header_t header = {
        .dial_hz = 2456700010u, .mode = "TEST", .level_pct = 75, .level_colour = TUI_GREEN,
    };
    for (int frame = 0; frame < 2; ++frame) {
        ls_wf_preview(LS_WF_OWNER_USER, bins, 64, &f);
        tui_frame_begin(&sf);
        tui_rect plot = ls_wf_draw_live(&sf, tui_rect_make(0, 0, 64, 24), &header, false);
        LS_EQ_INT(1, plot.y);
        LS_EQ_INT(23, plot.h);
        LS_EQ_UINT(header.dial_hz, ls_wf_header_frequency());
        char line[65];
        for (int x = 0; x < 64; ++x) line[x] = (char)g_back[x].ch;
        line[64] = '\0';
        LS_CHECK(strstr(line, "2456.700010 TEST |||||||..") != NULL);
        LS_CHECK(strstr(line, frame ? "2456.900" : "2456.580") != NULL);
        LS_CHECK(strstr(line, frame ? "2457.140" : "2456.820") != NULL);
        f.center_hz += 320000;
    }
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
}

LS_CASE(app_history_tracks_a_fixed_carrier_across_a_tune_and_back)
{
    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    ls_wf_cfg_t saved = *ls_wf_cfg(), cfg = saved;
    cfg.split_pct = 0;
    cfg.grain = LS_WF_GRAIN_SHADE;
    cfg.avg = 4;
    cfg.decim = 1;
    cfg.paused = false;
    ls_wf_cfg_set(&cfg);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_USER, "APP");
    ls_wf_feed_t f = FEED;
    f.scaled = true;
    for (int step = 0; step < 3; step++) {
        /* A quarter of the span is 16 columns. */
        f.center_hz = FEED.center_hz + (step == 1 ? FEED.span_hz/4 : 0);
        const int at = step == 1 ? 24 : 40;
        float bins[64] = {0};
        bins[at] = 1;
        for (int i = 0; i < 8; i++) ls_wf_push(LS_WF_OWNER_USER, bins, 64, &f);
        tui_frame_begin(&sf);
        ls_wf_draw_mini(&sf, tui_rect_make(0, 0, 64, 24));
        ls_wf_stats_t st;
        ls_wf_stats(&st);
        LS_EQ_INT(64, st.bins);
        for (int y = 0; y < 8*(step+1); y++) {
            LS_CHECK(g_back[y*64+at].ch != ' ');
            LS_CHECK(g_back[y*64+64-at].ch == ' ');
        }
    }
    ls_wf_cfg_set(&saved);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
}

LS_CASE(slow_sweep_uses_unfilled_history_space_for_the_graph)
{
    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    ls_wf_cfg_t saved = *ls_wf_cfg();
    ls_wf_cfg_t cfg = saved;
    cfg.split_pct = 50;
    cfg.grain = LS_WF_GRAIN_SHADE;
    cfg.paused = false;
    cfg.decim = 1;
    ls_wf_cfg_set(&cfg);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_FM, "FM");
    float bins[64];
    band(bins, 64, 32);
    ls_wf_feed_t f = FEED;
    f.period_ms = 18000;
    ls_wf_preview(LS_WF_OWNER_FM, bins, 64, &f);
    tui_frame_begin(&sf);
    ls_wf_draw_mini(&sf, tui_rect_make(0, 0, 64, 24));
    ls_wf_stats_t stats;
    ls_wf_stats(&stats);
    LS_EQ_INT(0, stats.rows);
    ls_wf_push(LS_WF_OWNER_FM, bins, 64, &f);
    tui_frame_begin(&sf);
    ls_wf_draw_mini(&sf, tui_rect_make(0, 0, 64, 24));
    ls_wf_stats(&stats);
    LS_EQ_INT(1, stats.rows);
    LS_EQ_INT(62, stats.bins);
    ls_wf_cfg_set(&saved);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
}

/* Draw the history alone into a 64x24 pane and report how many distinct
   colours a carrier-free stretch of it came out in. One colour is the fault:
   it means every bin in the band landed on the same level. */
static int floor_colours(int lo_col, int hi_col, int *out_drawn)
{
    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    tui_frame_begin(&sf);

    /* All waterfall, no spectrum. The default split gives half the pane to
       the spectrum, whose bars are SHORT when the floor is low - correctly
       so - and counting those blank rows as unpainted history is how the
       first version of this assertion failed against a working build. */
    ls_wf_cfg_t cfg = *ls_wf_cfg();
    cfg.split_pct = 0;
    ls_wf_cfg_set(&cfg);

    ls_wf_draw_mini(&sf, tui_rect_make(0, 0, 64, 24));

    uint8_t seen[256];
    memset(seen, 0, sizeof(seen));
    int colours = 0, drawn = 0;
    for (int y = 0; y < 24; y++) {
        for (int x = lo_col; x <= hi_col; x++) {
            const tui_cell *c = &g_back[y * 64 + x];
            if (c->ch == ' ') continue;
            drawn++;
            if (!seen[c->attr]) { seen[c->attr] = 1; colours++; }
        }
    }
    if (out_drawn) *out_drawn = drawn;
    return colours;
}

LS_CASE(the_waterfall_scales_to_the_band_and_forgets_a_resized_history)
{
    ls_wf_stats_t st;

    ls_wf_claim(LS_WF_OWNER_P25, "P25");

    /* ---- a history at one resolution ---------------------------------- */
    feed(192, 40, 96);
    ls_wf_stats(&st);
    LS_CHECK_MSG(st.hist_rows >= 40,
                 "40 rows at 192 bins left %d rows of history", st.hist_rows);

    /* ---- the same source, a different resolution ----------------------
       The history it wrote is unreadable at the new scale, so it goes.
       Keeping it is what drew the short waterfall. */
    feed(256, 1, 128);
    ls_wf_stats(&st);
    LS_CHECK_MSG(st.hist_rows == 1,
                 "a resolution change kept %d rows of a history written at "
                 "another bin count - they will be read at the wrong scale",
                 st.hist_rows);

    /* ---- and it is drawable again once it has been fed ----------------
       Enough rows to fill the pane twice over: `fine` packs two history rows
       into every cell, so a 24 row pane wants 48 and forty of them left four
       rows of it honestly blank - which the first version of the assertion
       below read as a mapping fault. */
    feed(256, 110, 128);
    LS_CHECK_MSG(ls_wf_idle_reason() == NULL,
                 "after a resolution change the waterfall says '%s'",
                 ls_wf_idle_reason() ? ls_wf_idle_reason() : "");

    const int lo_col = 2, hi_col = 20;
    int drawn = 0;
    int colours = floor_colours(lo_col, hi_col, &drawn);

    ls_wf_stats(&st);

    /* Printed on a pass as well as a failure: the scale is automatic, and
       a run that says which window it chose is the difference between
       "this test is green" and "this test is green for the right reason". */
    ls_wf_stats(&st);
    printf("    [scale lo=%u hi=%u top=%u rows=%d]\n",
           st.scale_lo, st.scale_hi, st.scale_top, st.hist_rows);

    const int floor_cells = 24 * (hi_col - lo_col + 1);
    LS_CHECK_MSG(drawn >= floor_cells - 4,
                 "the noise floor drew %d of %d cells of an all-history pane "
                 "- it is being mapped below the lowest level and left blank",
                 drawn, floor_cells);
    LS_CHECK_MSG(colours >= 2,
                 "the noise floor drew in %d colour: the whole floor is "
                 "collapsed into one level and the waterfall is a flat sheet",
                 colours);

    /* ---- and it is right from the FIRST rows, not eventually ---------- */

    ls_wf_claim(LS_WF_OWNER_FM, "FM");
    ls_wf_stats(&st);
    LS_CHECK_MSG(st.hist_rows == 0, "a fresh claim kept %d rows", st.hist_rows);

    float bins[LS_WF_BINS_MAX];
    band(bins, 256, 128);
    for (int r = 0; r < 3; r++) ls_wf_push(LS_WF_OWNER_FM, bins, 256, &FEED);

    colours = floor_colours(lo_col, hi_col, &drawn);
    LS_CHECK_MSG(colours >= 2,
                 "three rows after a claim the floor is in %d colour - the "
                 "scale has not caught up and the band reads as saturated",
                 colours);

    ls_wf_stats(&st);
    LS_CHECK_MSG(st.scale_hi > st.scale_lo,
                 "the colour window is inverted: lo=%u hi=%u",
                 st.scale_lo, st.scale_hi);
    LS_CHECK_MSG(st.scale_top >= st.scale_hi,
                 "the spectrum's top (%u) is below the colour window's (%u), "
                 "so a bar can saturate while its colour does not",
                 st.scale_top, st.scale_hi);
}

LS_CASE(a_written_row_keeps_its_colours_when_the_scale_moves)
{
    ls_wf_claim(LS_WF_OWNER_REC, "REC");

    ls_wf_cfg_t cfg = *ls_wf_cfg();
    cfg.split_pct = 0;
    cfg.grain = LS_WF_GRAIN_ASCII;
    cfg.avg = 1;
    cfg.decim = 1;
    cfg.paused = false;
    ls_wf_cfg_set(&cfg);

    float quiet[LS_WF_BINS_MAX], loud[LS_WF_BINS_MAX];
    band(quiet, 256, 128);
    for (int i = 0; i < 256; i++)
        loud[i] = 0.55f + 0.20f * (float)(i % 7) / 7.0f;

    for (int r = 0; r < 12; r++) ls_wf_push(LS_WF_OWNER_REC, quiet, 256, &FEED);

    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    tui_frame_begin(&sf);
    ls_wf_draw_mini(&sf, tui_rect_make(0, 0, 64, 24));

    static tui_cell before[64 * 24];
    memcpy(before, g_back, sizeof(before));
    int drawn = 0;
    for (int i = 0; i < 12 * 64; i++) if (before[i].ch != ' ') drawn++;
    LS_CHECK_MSG(drawn > 64,
                 "the quiet rows drew only %d cells, so this case proves "
                 "nothing", drawn);

    /* Newest is the top row, so the old rows move down by one per push. */
    const int NEW = 3;
    for (int r = 0; r < NEW; r++) ls_wf_push(LS_WF_OWNER_REC, loud, 256, &FEED);

    tui_frame_begin(&sf);
    ls_wf_draw_mini(&sf, tui_rect_make(0, 0, 64, 24));

    int changed = 0;
    for (int y = 0; y < 12; y++)
        for (int x = 0; x < 64; x++) {
            const tui_cell *a = &before[y * 64 + x];
            const tui_cell *b = &g_back[(y + NEW) * 64 + x];
            if (a->ch != b->ch || a->attr != b->attr) changed++;
        }

    ls_wf_stats_t st;
    ls_wf_stats(&st);
    LS_CHECK_MSG(changed == 0,
                 "%d cells of rows written before the loud ones changed when "
                 "the automatic window moved to lo=%u hi=%u - the written "
                 "history is being re-coloured", changed,
                 st.scale_lo, st.scale_hi);
}

static uint32_t tuned_mark;
static ls_wf_owner_t tuned_owner;
static bool accept_mark(ls_wf_owner_t owner,uint32_t hz)
{tuned_owner=owner;tuned_mark=hz;return true;}
LS_CASE(waterfall_cursor_moves_without_tuning_and_space_commits)
{
    tui_surface sf;tui_surface_setup(&sf,g_back,g_front,64,24);
    ls_wf_cfg_t saved=*ls_wf_cfg(),cfg=saved;
    cfg.paused=false;cfg.decim=1;ls_wf_cfg_set(&cfg);
    ls_wf_claim(LS_WF_OWNER_NONE,NULL);ls_wf_claim(LS_WF_OWNER_P25,"P25");
    float bins[64];band(bins,64,32);ls_wf_push(LS_WF_OWNER_P25,bins,64,&FEED);
    tui_frame_begin(&sf);ls_wf_draw_mini(&sf,tui_rect_make(0,0,64,24));
    ls_wf_set_tuner(accept_mark);tuned_mark=0;
    uint32_t center=ls_wf_marker_hz();LS_CHECK(center>0);
    LS_CHECK(ls_wf_key(LS_TK_RIGHT,0));
    LS_CHECK(ls_wf_marker_hz()>center);LS_EQ_INT(tuned_mark,0);
    LS_CHECK(ls_wf_key(LS_TK_LEFT,0));LS_EQ_INT(ls_wf_marker_hz(),center);
    LS_CHECK(ls_wf_touch(20,10));
    uint32_t expected=ls_wf_marker_hz();LS_CHECK(expected>0);
    ls_wf_key(LS_TK_CHAR,' ');LS_EQ_INT(tuned_mark,expected);LS_EQ_INT(tuned_owner,LS_WF_OWNER_P25);
    LS_CHECK(ls_wf_marker_hz()>0);
    ls_wf_touch(20,10);ls_wf_claim(LS_WF_OWNER_FM,"FM");tuned_mark=0;
    ls_wf_key(LS_TK_CHAR,'y');LS_EQ_INT(tuned_mark,0);
    ls_wf_set_tuner(NULL);ls_wf_cfg_set(&saved);
}


/* THE INSTRUMENT HAS TO BE RIGHT BEFORE IT IS USEFUL.

   These numbers exist so that "the waterfall looks wrong" can be settled
   with a measurement instead of an opinion - reading a character dump and
   forming one produced two wrong diagnoses and two bad changes in a single
   afternoon. A histogram that is itself wrong would be worse than none,
   because it would be believed.

   So: the counts must add up to the bins pushed, at_floor must be exactly
   the bins the renderer draws as nothing, and a flat row and a spread row
   must be distinguishable by the numbers alone. */
LS_CASE(the_level_histogram_accounts_for_every_bin_it_was_given)
{
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_P25, "P25");

    float bins[64];
    for (int i = 0; i < 64; i++) bins[i] = (float)i / 63.0f;
    ls_wf_feed_t f = { .center_hz = 915000000u, .span_hz = 26000000u,
                       .floor_db = -120.0f, .top_db = -40.0f, .live = true };
    ls_wf_push(LS_WF_OWNER_P25, bins, 64, &f);

    ls_wf_stats_t st;
    ls_wf_stats(&st);

    int total = 0;
    for (int v = 0; v < 16; v++) total += st.level_hist[v];
    LS_EQ_INT(64, total);
    /* And it reports what it counted, not the columns on screen. */
    LS_EQ_INT(64, st.row_bins);

    /* The extremes the histogram reports are the extremes it counted. */
    LS_CHECK(st.level_hist[st.level_lo] > 0);
    LS_CHECK(st.level_hist[st.level_hi] > 0);
    LS_CHECK(st.level_lo <= st.level_hi);
    for (int v = 0; v < st.level_lo; v++) LS_EQ_INT(0, st.level_hist[v]);
    for (int v = st.level_hi + 1; v < 16; v++) LS_EQ_INT(0, st.level_hist[v]);

    /* levels_used is the count of buckets that have anything in them. */
    int used = 0;
    for (int v = 0; v < 16; v++) if (st.level_hist[v]) used++;
    LS_EQ_INT(used, st.levels_used);

    /* at_floor and at_ceiling are the end buckets, not a separate count. */
    LS_EQ_INT(st.level_hist[0], st.at_floor);
    LS_EQ_INT(st.level_hist[15], st.at_ceiling);
}

/* A ramp spends its bins across the range; a flat row piles them into one
   bucket. If the instrument cannot tell those two apart it cannot answer
   the question it was built for. */
LS_CASE(a_flat_row_and_a_ramp_are_distinguishable_by_the_numbers_alone)
{
    ls_wf_feed_t f = { .center_hz = 915000000u, .span_hz = 26000000u,
                       .floor_db = -120.0f, .top_db = -40.0f, .live = true };
    float bins[64];

    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_P25, "P25");
    for (int i = 0; i < 64; i++) bins[i] = (float)i / 63.0f;
    ls_wf_push(LS_WF_OWNER_P25, bins, 64, &f);
    ls_wf_stats_t ramp;
    ls_wf_stats(&ramp);

    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_P25, "P25");
    for (int i = 0; i < 64; i++) bins[i] = 0.5f;
    ls_wf_push(LS_WF_OWNER_P25, bins, 64, &f);
    ls_wf_stats_t flat;
    ls_wf_stats(&flat);

    LS_CHECK_MSG(ramp.levels_used > flat.levels_used,
                 "ramp used %u levels, flat used %u - the histogram cannot "
                 "tell a picture from a wash",
                 (unsigned)ramp.levels_used, (unsigned)flat.levels_used);
    LS_EQ_INT(1, flat.levels_used);
    LS_EQ_INT(64, flat.level_hist[flat.level_lo]);
}

/* THE BLACK-SPOT CASE, stated as a measurement.

   The first version of this asserted that a uniformly crushed row goes
   black, and it failed - correctly. track_scale re-expands a row that is
   consistently low, so a whole band sitting quietly near the bottom comes
   back up within a few rows. That is the auto-scale doing its job.

   What actually blacks bins out is a LOW TAIL: a dense cluster with a
   handful of bins some way below it. The floor estimate is the 25th
   percentile less six, which on that shape lands above the tail, and the
   tail clips to level zero on every row - the same columns, every time,
   which reads as vertical stripes rather than speckle. That is the shape a
   902-928 sweep measured on real hardware: fifty-four bins inside four dB
   of each other and ten bins six to thirteen dB below them.

   This pins that the instrument reports those bins, because that count is
   the whole reason it exists. */
LS_CASE(a_low_tail_is_reported_as_bins_on_the_floor)
{
    ls_wf_feed_t f = { .center_hz = 915000000u, .span_hz = 26000000u,
                       .floor_db = -120.0f, .top_db = -40.0f, .live = true };
    float bins[64];

    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_P25, "P25");
    /* The measured shape, normalised: the cluster tight, the tail well
       below it, and the tail contiguous so it draws as a stripe. */
    for (int i = 0; i < 64; i++) bins[i] = 0.62f + (float)(i % 4) * 0.01f;
    for (int i = 8; i < 18; i++) bins[i] = 0.42f;
    const ls_wf_cfg_t saved = *ls_wf_cfg();
    ls_wf_cfg_t cfg = saved;
    cfg.grain = LS_WF_GRAIN_DENSE;      /* characters mark the noise; pixels leave it dark */
    ls_wf_cfg_set(&cfg);
    for (int r = 0; r < 12; r++) ls_wf_push(LS_WF_OWNER_P25, bins, 64, &f);

    ls_wf_stats_t st;
    ls_wf_stats(&st);
    ls_wf_cfg_set(&saved);
    LS_CHECK_MSG(st.at_floor >= 8,
                 "a ten bin low tail reported only %u bins on the floor",
                 (unsigned)st.at_floor);
    LS_CHECK_MSG(st.at_floor <= 20,
                 "%u bins on the floor - the cluster went black too, which "
                 "is a different fault", (unsigned)st.at_floor);
    /* And the cluster above it still has somewhere to be drawn. */
    LS_CHECK_MSG(st.level_hi >= 4,
                 "the cluster only reached level %u", (unsigned)st.level_hi);
}

/* THE LORA SWEEP IS ALREADY SCALED, AND STRETCHING IT AGAIN BREAKS IT.

   The SX1262 sweep reports RSSI in half decibels and its feed maps each row
   into its own window of at least 26 dB. Auto-contrast on top of that took
   the quarter-percentile of a few quantised noise values as the floor, so a
   quarter of the bins drew as level 0 - black holes in the picture - and
   the window chased the noise from row to row. A feed that says it is
   scaled is drawn through a fixed window: quiet noise sits low and steady,
   nothing drops to the floor, and a real signal still stands out. */
LS_CASE(a_scaled_feed_is_not_stretched_again)
{
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_LORA, "LORA");
    const float floor_db = -105.0f, top_db = -79.0f;
    unsigned seed = 1;
    ls_wf_stats_t st;
    int worst_floor = 0, lo_min = 255, lo_max = 0;
    for (int row = 0; row < 24; row++) {
        float bins[64];
        for (int i = 0; i < 64; i++) {
            seed = seed * 1103515245u + 12345u;
            /* The upper half of the band reads a couple of dB quieter. */
            const float dbm = (i < 32 ? -100.0f : -102.5f) + 0.5f * (float)((seed >> 16) % 5);
            bins[i] = (dbm - floor_db) / (top_db - floor_db);
        }
        bins[40] = (-86.0f - floor_db) / (top_db - floor_db);   /* a carrier */
        ls_wf_feed_t f = { .center_hz = 915000000u, .span_hz = 26000000u,
                           .floor_db = floor_db, .top_db = top_db,
                           .live = true, .scaled = true };
        ls_wf_push(LS_WF_OWNER_LORA, bins, 64, &f);
        ls_wf_stats(&st);
        if (row >= 8) {
            if (st.at_floor > worst_floor) worst_floor = st.at_floor;
            if (st.scale_lo < lo_min) lo_min = st.scale_lo;
            if (st.scale_lo > lo_max) lo_max = st.scale_lo;
        }
    }
    LS_CHECK_MSG(worst_floor == 0, "%d bins drawn at the floor", worst_floor);
    LS_CHECK_MSG(lo_max == lo_min, "window moved %d..%d between rows", lo_min, lo_max);
    /* Noise stays in the bottom few levels; the carrier is well above it. */
    LS_CHECK_MSG(st.level_lo >= 1 && st.level_lo <= 4, "noise at level %d", st.level_lo);
    LS_CHECK_MSG(st.level_hi >= st.level_lo + 5, "carrier level %d vs noise %d",
                 st.level_hi, st.level_lo);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
}

LS_CASE(back_exits_with_an_automatic_marker_and_m_clears_it)
{
    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_FM, "FM");
    float bins[64]; band(bins,64,32);
    ls_wf_push(LS_WF_OWNER_FM,bins,64,&FEED);
    tui_frame_begin(&sf); ls_wf_draw_mini(&sf,tui_rect_make(0,0,64,24));
    LS_CHECK(ls_wf_marker_hz() != 0);
    LS_CHECK(!ls_wf_key(LS_TK_ESC,0));
    LS_CHECK(ls_wf_key(LS_TK_CHAR,'m'));
    LS_EQ_UINT(0,ls_wf_marker_hz());
}

LS_CASE(a_falls_key_cannot_change_contrast_after_an_empty_receiver_frame)
{
    tui_surface sf;
    tui_surface_setup(&sf, g_back, g_front, 64, 24);
    const tui_rect area = tui_rect_make(0, 0, 64, 24);
    ls_wf_cfg_t saved = *ls_wf_cfg(), cfg = saved;
    cfg.paused = false;
    ls_wf_cfg_set(&cfg);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
    ls_wf_claim(LS_WF_OWNER_FM, "FALLS");
    feed(64, 2, 32);
    tui_frame_begin(&sf);
    ls_wf_draw_falls(&sf, area, NULL);

    int x = -1, y = -1;
    for (int row = 0; row < sf.h; row++) {
        for (int col = 0; col + 5 < sf.w; col++) {
            const tui_cell *c = &g_back[row*sf.w+col];
            if (c[0].ch == 'C' && c[1].ch == 'N' && c[2].ch == 'T' &&
                c[3].ch == 'R' && c[4].ch == 'S' && c[5].ch == 'T') {
                x = col + 2;
                y = row;
            }
        }
    }
    LS_CHECK(x >= 0);
    if (x >= 0) {
        LS_CHECK(ls_wf_touch(x, y));
        const ls_wf_cfg_t before = *ls_wf_cfg();
        ls_wf_claim(LS_WF_OWNER_NONE, NULL);
        ls_wf_claim(LS_WF_OWNER_FM, "RECEIVER");
        tui_frame_begin(&sf);
        ls_wf_draw_mini(&sf, area);
        LS_CHECK(!ls_wf_touch(x, y));
        LS_CHECK(before.ref == ls_wf_cfg()->ref && before.range == ls_wf_cfg()->range);
    }
    ls_wf_cfg_set(&saved);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);
}
