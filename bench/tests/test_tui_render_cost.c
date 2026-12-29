/* LS_TEST_SOURCES: ls_tui.c, ls_waterfall.c and scr_p25.c, panel stubbed */

#include "ls_test.h"
#include "ls_tui.h"
#include "ls_theme.h"
#include "ls_tui_screen.h"
#include "ls_font.h"
#include "ls_panel.h"
#include "ls_pull.h"
#include "p25_state.h"
#include "ls_waterfall.h"
#include "ls_tui_ui.h"
#include "ls_sweep_ui.h"
#include "ls_sweep_app.h"
#include "ls_sweep_scope.h"
#include "apps/fm/fm_state.h"
#include <math.h>
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------- panel stub -- */

#define NATIVE_W 568
#define NATIVE_H 1232

void ls_slide_want(int side) { (void)side; }          /* the slide sheets, not linked here */
static uint16_t g_fb[NATIVE_W * NATIVE_H];
static bool g_cells_only;
static uint16_t g_before[NATIVE_W * NATIVE_H];
static bool g_watch, g_early_write;
static unsigned g_publishes;

int64_t __real_esp_timer_get_time(void);
int64_t __wrap_esp_timer_get_time(void)
{
    if (g_watch && !g_publishes && memcmp(g_fb, g_before, sizeof(g_fb)))
        g_early_write = true;
    return __real_esp_timer_get_time();
}

bool ls_panel_fb(ls_panel_fb_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->pixels = g_cells_only ? NULL : g_fb;
    out->width  = NATIVE_W;
    out->height = NATIVE_H;
    return true;
}
void ls_panel_fb_present(void) { }
void ls_panel_fb_present_rows(int y0, int y1)
{
    (void)y0;
    (void)y1;
    if (g_watch) g_publishes++;
}

/* ---------------------------------------------------------------- fakes -- */

p25_state_t P25;
fm_state_t FM;
scan_state_t SCAN;
uint32_t s_tune_freq_hz;

/* Radio actions reached by the shared controls. */
bool ls_radios_who(const char *owner, const char **app) { (void)owner; (void)app; return false; }
bool ls_radios_stop(const char *owner, const char **app) { (void)owner; (void)app; return false; }
void ls_rf_adjust(char id, int dir) { (void)id; (void)dir; }
void lakeshark_fm_set_gain(int tenths) { FM.gain_tenths = tenths; }
void lakeshark_fm_set_gain_live(int tenths) { FM.gain_tenths = tenths; }
void lakeshark_p25_set_gain(int tenths) { P25.rtl_gain_tenths = tenths; }
int lakeshark_fm_squelch_get(void) { return FM.squelch_tenths; }

void p25_get_receiver_status(ls_iq_control_status_t *out)
{
    if (out) memset(out, 0, sizeof(*out));
}
/* A moving spectrum, so every history row differs from the one above it and
   every visible cell genuinely changes. A static spectrum would let the diff
   renderer skip rows and flatter the measurement. */
static int s_phase;

#define BINS 120

static uint32_t s_period_ms;      /* what the feed says of itself; 0 is a live receiver */
static void feed_row(void)
{
    ls_wf_claim(LS_WF_OWNER_P25, "P25");

    float bins[BINS];
    for (int i = 0; i < BINS; i++)
        bins[i] = (float)((i + s_phase) % 9) / 8.0f;
    s_phase++;

    const ls_wf_feed_t f = {
        .center_hz = 851000000u,
        .span_hz = 240000u,
        .floor_db = -110.0f,
        .top_db = -20.0f,
        .live = true,
        .note = NULL,
        .period_ms = s_period_ms,
    };
    ls_wf_push(LS_WF_OWNER_P25, bins, BINS, &f);
}

/* ------------------------------------------------------------- helpers -- */

extern const ls_tui_screen_t ls_scr_p25;

/* Draw the signal page into a pane of the given height and report how many
   cells the renderer actually pushed on a settled frame. */

#define PANE_W 44

static int cells_for_pane(int pane_h)
{
    tui_surface *sf = ls_tui_surface();
    tui_rect area = { 2, 2, PANE_W, pane_h };

    int last = 0;
    for (int i = 0; i < 60; i++) {
        feed_row();
        tui_frame_begin(sf);
        /* The waterfall directly, not the screen that contains it. */

        ls_wf_draw(sf, area);
        last = ls_tui_present();
    }
    return last;
}

/* These cases measure the cell renderer's diff, so they draw the history in
   cells (ASCII skips the floor the way the shaded cells did); the pixel
   history has its own case below. */
static void pin_grain(int grain)
{
    ls_wf_cfg_t cfg = *ls_wf_cfg();
    cfg.grain = (uint8_t)grain;
    ls_wf_cfg_set(&cfg);
}

static void to_signal_page(void)
{
    pin_grain(LS_WF_GRAIN_ASCII);
    ls_scr_p25.key(LS_TK_CHAR, '2');
}

/* ---------------------------------------------------------------- cases -- */

LS_CASE(a_taller_pane_costs_more_but_only_in_proportion)
{
    LS_CHECK(ls_tui_begin(568, 1232));
    to_signal_page();

    /* The spectrum takes a fixed share of the pane and the history takes the
       rest, so past a point every extra row is split between the two and the
       cost climbs with the pane. Two heights sixteen rows apart should differ
       by about sixteen rows of cells, not by a multiple of that. */
    int small = cells_for_pane(24);
    int large = cells_for_pane(40);

    LS_CHECK_MSG(large > small,
                 "a 40-row pane drew %d cells, a 24-row pane drew %d",
                 large, small);

    int growth = large - small;
    LS_CHECK_MSG(growth <= 16 * PANE_W,
                 "sixteen more rows cost %d cells, more than sixteen rows hold",
                 growth);
    ls_tui_end();
}

LS_CASE(the_cost_is_linear_in_the_rows_drawn)
{

    LS_CHECK(ls_tui_begin(568, 1232));
    to_signal_page();

    /* Kept well below the ring depth on purpose: at the depth the history
       saturates by design and the increments stop, which is correct
       behaviour and not the linearity this case is about. */
    static const int H[] = { 20, 28, 36, 44 };
    int c[4];
    for (int i = 0; i < 4; i++) c[i] = cells_for_pane(H[i]);

    /* Each step adds eight rows. The increments should resemble each other:
       if one is more than three times another, the relationship is not
       linear and something is redrawing more than it shows. */
    int d1 = c[1] - c[0], d2 = c[2] - c[1], d3 = c[3] - c[2];
    LS_CHECK_MSG(d1 > 0 && d2 > 0 && d3 > 0,
                 "increments %d, %d, %d - a taller pane must draw more",
                 d1, d2, d3);

    int lo = d1 < d2 ? (d1 < d3 ? d1 : d3) : (d2 < d3 ? d2 : d3);
    int hi = d1 > d2 ? (d1 > d3 ? d1 : d3) : (d2 > d3 ? d2 : d3);
    LS_CHECK_MSG(hi <= lo * 3,
                 "increments %d, %d, %d are not proportional", d1, d2, d3);
    ls_tui_end();
}

LS_CASE(the_waterfall_never_draws_more_cells_than_its_pane_holds)
{
    /* The hard bound. Whatever the ring depth, a frame cannot legitimately
       push more cells than the pane contains, and a frame that does is
       writing somewhere it should not. */
    LS_CHECK(ls_tui_begin(568, 1232));
    to_signal_page();

    static const int H[] = { 20, 30, 40, 50, 60 };
    for (unsigned i = 0; i < sizeof(H) / sizeof(H[0]); i++) {
        int drawn = cells_for_pane(H[i]);
        LS_CHECK_MSG(drawn <= PANE_W * H[i],
                     "a %dx%d pane pushed %d cells", PANE_W, H[i], drawn);
    }
    ls_tui_end();
}

LS_CASE(a_page_with_nothing_moving_costs_almost_nothing)
{
    /* The diff renderer's whole reason for existing. The signal page is the
       wrong place to measure it: its history ring advances every frame by
       design, so every visible row genuinely changes and a low number there
       would mean the waterfall had stopped. The decode page is static text,
       which is what a settled screen actually looks like. */
    LS_CHECK(ls_tui_begin(568, 1232));
    ls_scr_p25.key(LS_TK_LEFT, 0);
    ls_scr_p25.key(LS_TK_LEFT, 0);

    tui_surface *sf = ls_tui_surface();
    tui_rect area = { 2, 2, PANE_W, 40 };

    tui_frame_begin(sf);
    ls_scr_p25.draw(sf, area);
    int first = ls_tui_present();

    tui_frame_begin(sf);
    ls_scr_p25.draw(sf, area);
    int second = ls_tui_present();

    LS_CHECK_MSG(first > 0, "the first frame drew nothing");
    LS_CHECK_MSG(second * 4 < first,
                 "an unchanged frame pushed %d cells against the first %d",
                 second, first);
    ls_tui_end();
}

LS_CASE(settled_radio_and_settings_do_not_repaint_in_either_orientation)
{
    for (int wide = 0; wide < 2; wide++) {
        LS_CHECK(ls_tui_begin(wide ? 1232 : 568, wide ? 568 : 1232));
        int cols, rows;
        ls_tui_geometry(&cols, &rows, NULL, NULL);
        tui_rect area = {1, 5, cols - 2, rows - 6};
        tui_surface *sf = ls_tui_surface();
        for (int settings = 0; settings < 2; settings++) {
            ls_scr_p25.key(LS_TK_CHAR, settings ? '3' : '0');
            tui_frame_begin(sf);
            ls_scr_p25.draw(sf, area);
            ls_tui_present();
            tui_frame_begin(sf);
            ls_scr_p25.draw(sf, area);
            int cells = ls_tui_present();
            LS_CHECK_MSG(cells == 0, "wide=%d settings=%d repainted %d cells",
                         wide, settings, cells);
            if (settings) ls_scr_p25.key(LS_TK_ESC, 0);
        }
        ls_tui_end();
    }
}

LS_CASE(the_landscape_signal_page_stays_within_its_measured_cost)
{

    LS_CHECK(ls_tui_begin(1232, 568));
    to_signal_page();

    tui_surface *sf = ls_tui_surface();
    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    tui_rect area = { 1, 2, cols - 2, rows - 3 };

    int last = 0;
    for (int i = 0; i < 60; i++) {
        feed_row();
        tui_frame_begin(sf);
        ls_scr_p25.draw(sf, area);
        last = ls_tui_present();
    }

    LS_CHECK_MSG(last <= 1900,
                 "the signal page now pushes %d cells a frame, was 1701", last);
    LS_CHECK_MSG(last > 900,
                 "the signal page pushes only %d cells - has it stopped?", last);
    ls_tui_end();
}

LS_CASE(bottom_controls_do_not_accept_taps_in_rounded_corners)
{
    ls_tui_set_corner_radius(72);
    LS_CHECK(ls_tui_begin(568, 1232));
    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    tui_surface *sf = ls_tui_surface();
    tui_rect bar = {0, rows - 12, cols, 12};
    const ls_btn_t buttons[] = {
        {"ONE", NULL, 'a'}, {"TWO", NULL, 'b'}, {"THREE", NULL, 'c'},
        {"FOUR", NULL, 'd'}, {"FIVE", NULL, 'e'}, {"SIX", NULL, 'f'},
        {"SEVEN", NULL, 'g'}, {"EIGHT", NULL, 'h'}, {"NINE", NULL, 'i'},
        {"TEN", NULL, 'j'}, {"TUNE MARK", NULL, 'y'}
    };
    tui_frame_begin(sf);
    ls_btn_bar_raised(sf, bar, buttons, 11, -1);
    for (int y = bar.y; y < rows; ++y) {
        int pad = ls_tui_corner_pad(y);
        for (int x = 0; x < pad; ++x) {
            LS_EQ_INT(ls_btn_hit(x, y), -1);
            LS_EQ_INT(ls_btn_hit(cols - x - 1, y), -1);
        }
    }
    LS_EQ_INT(ls_btn_shortcut('y', LS_BTN_SLOT_SCREEN), 10);
    ls_tui_end();
    ls_tui_set_corner_radius(40);
}

/* The radio panel shows system volume; this screen test does not run audio. */
int audio_volume_get(void) { return 60; }
void audio_volume_preview(int v) { (void)v; }
void audio_volume_set(int v) { (void)v; }
static bool s_muted;
bool audio_is_muted(void) { return s_muted; }
void audio_toggle_mute(void) { s_muted = !s_muted; }
/* A slider drag on P25's GAIN moves the receiver through this. */
void p25_request_gain(int tenths) { (void)tenths; }

/* scr_p25.c gained a profile picker, which reaches the PROGRAM session.  That
   session lives in p25_program_sd.c, which the bench deliberately does not
   link - a host test that really loaded a profile off a card would be lying
   about what it exercised.  NULL here is the same first-run empty state a
   board shows before any profile has been read. */
#include "p25_program.h"
const p25_program_t *p25_program_session(void) { return NULL; }
bool p25_program_request_reload_path(const char *path)
{ (void)path; return false; }
int p25_program_last_auto(int set) { return set < 0 ? 1 : set; }

LS_CASE(sweep_real_contacts_have_zero_settled_frame_cost) {
    ls_sweep_init();ls_sweep_clear();ls_sweep_defaults();ls_sweep_start(true);
    int64_t now=esp_timer_get_time();
    for(unsigned i=0;i<15;i++) {
        uint8_t mac[6]={1,2,3,4,5,(uint8_t)i};
        ls_sweep_match_t m={.category=i%4,.label="Receiver contact",.vendor="Unverified"};
        ls_sweep_observe(mac,0,0,-45-(i*11)%45,&m,now);
    }
    uint8_t target[6]={1,2,3,4,5,2};ls_sweep_hunt(target,0,0);
    for(int wide=0;wide<2;wide++) {
        LS_CHECK(ls_tui_begin(wide?1232:568,wide?568:1232));
        ls_sweep_match_t before={.category=SW_DRONE,.label="Receiver contact",.vendor="Unverified"};
        ls_sweep_observe(target,0,0,-67,&before,now);
        int cols,rows;ls_tui_geometry(&cols,&rows,NULL,NULL);
        tui_rect area={1,5,cols-2,rows-6};tui_surface *sf=ls_tui_surface();
        tui_frame_begin(sf);ls_scr_sweep.draw(sf,area);ls_tui_present();
        for(int frame=0;frame<5;frame++) {
            tui_frame_begin(sf);ls_scr_sweep.draw(sf,area);
            int cells=ls_tui_present();
            LS_CHECK_MSG(cells==0,"SWEEP wide=%d unchanged frame pushed %d cells",wide,cells);
        }
        /* A genuine new reading should affect only a small part of the frame. */
        ls_sweep_match_t m={.category=SW_DRONE,.label="Receiver contact",.vendor="Unverified"};
        ls_sweep_observe(target,0,0,-49,&m,now);
        tui_frame_begin(sf);ls_scr_sweep.draw(sf,area);int cells=ls_tui_present();
        LS_CHECK_MSG(cells>0 && cells<cols*rows/4,"SWEEP advert pushed %d cells",cells);
        ls_tui_end();
    }
    ls_sweep_clear();
}

static bool sweep_loudest_title(const tui_surface *sf,tui_rect a,int y) {
    static const char title[]=" LOUDEST ";
    for(int x=a.x;x+9<=a.x+a.w;x++) {
        int k=0;while(k<9 && sf->back[y*sf->w+x+k].ch==title[k]) k++;
        if(k==9) return true;
    }
    return false;
}

LS_CASE(sweep_category_rows_history_and_hunt_heat_in_both_orientations) {
    int64_t saved=esp_timer_get_time();ls_shim_time_set(120000000);
    const uint8_t hues[]={TUI_YELLOW,TUI_MAGENTA,TUI_CYAN,TUI_GREEN,TUI_RED};
    for(int wide=0;wide<2;wide++) {
        ls_sweep_init();ls_sweep_clear();ls_sweep_defaults();ls_sweep_start(true);
        ls_sweep_settings_t settings;ls_sweep_settings_get(&settings);settings.enabled=31;ls_sweep_settings_set(&settings);
        for(int c=0;c<5;c++) {
            uint8_t mac[6]={1,2,3,4,5,c};ls_sweep_match_t m={.category=c};
            snprintf(m.label,sizeof(m.label),"CATEGORY-%d",c);
            for(int j=0;j<24;j++) ls_sweep_observe(mac,0,0,-95+c*12,&m,120000000-(23-j)*2500000LL);
        }
        LS_CHECK(ls_tui_begin(wide?1232:568,wide?568:1232));
        int cols,rows;ls_tui_geometry(&cols,&rows,NULL,NULL);
        tui_rect a={1,5,cols-2,rows-6};tui_surface *sf=ls_tui_surface();
        for(int daylight=0;daylight<2;daylight++) {
            ls_tui_set_daylight(daylight);tui_frame_begin(sf);ls_scr_sweep.draw(sf,a);ls_tui_present();
            for(int c=0;c<5;c++) {
                bool found=false,history=false;
                for(int y=a.y;y<a.y+a.h;y++) for(int x=a.x;x<a.x+a.w-10;x++) {
                    int at=y*sf->w+x;
                    if(sf->back[at].ch!='C' || sf->back[at+8].ch!='-' || sf->back[at+9].ch!='0'+c) continue;
                    for(int k=0;k<10;k++) LS_EQ_INT(sf->back[at+k].attr, TUI_ATTR(hues[c]|TUI_BRIGHT,TUI_BLACK));
                    /* The panel under a short list names the loudest contact
                       in its top edge. That line is no row of the list. */
                    if(sweep_loudest_title(sf,a,y)) {LS_EQ_INT(c,4);continue;}
                    found=true;
                    /* Category spine in the same hue at the row's left edge. */
                    bool spine=false;
                    for(int k=a.x;k<x;k++) {
                        tui_cell s=sf->back[y*sf->w+k];
                        spine|=(s.ch==LS_TUI_BLOCK_LEFT || s.ch==LS_TUI_SEXT(0x05)) && s.attr==TUI_ATTR(hues[c]|TUI_BRIGHT,TUI_BLACK);
                    }
                    LS_CHECK_MSG(spine,"wide=%d category=%d spine missing",wide,c);
                    /* History rides beside the row when wide, under its meter otherwise. */
                    for(int hy=y;hy<=y+1 && !history;hy++) for(int k=0;k<a.w;k++) {
                        tui_cell cell=sf->back[hy*sf->w+a.x+k];
                        if(cell.ch>=0x2800 && cell.ch<=0x28ff) {history=true;LS_EQ_INT(cell.attr,TUI_ATTR(hues[c]|TUI_BRIGHT,TUI_BLACK));}
                    }
                }
                LS_CHECK_MSG(found && history,"wide=%d category=%d label/history missing",wide,c);
            }
            tui_frame_begin(sf);ls_scr_sweep.draw(sf,a);LS_EQ_INT(ls_tui_present(),0);
        }
        ls_tui_set_daylight(false);
        ls_scr_sweep.key(LS_TK_CHAR,'h');ls_scr_sweep.key(LS_TK_CHAR,'v');
        tui_frame_begin(sf);ls_scr_sweep.draw(sf,a);ls_tui_present();
        /* HUNT gauge on the strongest contact (-47 dBm): VFD segments with the
           cold end lit bright blue, the top still unlit and faint, the scale
           in all four heat hues, and the house cyan frame around it. */
        int lit_cold=0,ghost=0;bool scale[4]={0},frame=false;
        const uint8_t ramp[4]={TUI_BLUE,TUI_CYAN,TUI_YELLOW,TUI_RED};
        for(int y=a.y;y<a.y+a.h;y++) for(int x=a.x;x<a.x+a.w;x++) {
            tui_cell cell=sf->back[y*sf->w+x];
            if(cell.ch==LS_TUI_BLOCK_FULL || cell.ch==LS_TUI_BLOCK_LEFT) {
                lit_cold+=cell.attr==TUI_ATTR(TUI_BLUE|TUI_BRIGHT,TUI_BLACK);
                ghost+=cell.attr==TUI_ATTR(TUI_BLACK|TUI_BRIGHT,TUI_BLACK);
            }
            if(cell.ch=='-' && x+1<a.x+a.w && sf->back[y*sf->w+x+1].ch>='0' && sf->back[y*sf->w+x+1].ch<='9')
                for(int z=0;z<4;z++) scale[z]|=cell.attr==TUI_ATTR(ramp[z],TUI_BLACK);
            frame|=cell.ch=='+' && cell.attr==TUI_ATTR(TUI_CYAN,TUI_BLACK);
        }
        LS_CHECK_MSG(lit_cold>0 && ghost>0,"wide=%d gauge lit=%d ghost=%d",wide,lit_cold,ghost);
        LS_CHECK(scale[0] && scale[1] && scale[2] && scale[3] && frame);
        tui_frame_begin(sf);ls_scr_sweep.draw(sf,a);LS_EQ_INT(ls_tui_present(),0);
        ls_scr_sweep.key(LS_TK_CHAR,'v');ls_tui_end();
    }
    ls_sweep_clear();ls_shim_time_set(saved);
}

/* The same busiest page with the history in panel pixels, from an empty
   history to a full one, the clock moving at the board's 40 ms cadence. The
   panel moves what it shows, so a frame pushes the new rows' cells and the
   chrome that changed, a fraction of the 1701 the cells cost.

   The receiver layout keeps the trace and waterfall at a fixed height
   while history fills. Check all frames after the page opens. */
static void pixels_from_empty(int row_ms, uint32_t period_ms)
{
    enum { FRAME_MS = 40 };
    LS_CHECK(ls_tui_begin(1232, 568));
    ls_scr_p25.key(LS_TK_CHAR, '2');
    pin_grain(LS_WF_GRAIN_PIXEL);
    ls_wf_claim(LS_WF_OWNER_NONE, NULL);        /* a change of owner clears the history */
    s_period_ms = period_ms;
    tui_surface *sf = ls_tui_surface();
    int cols, rows;
    ls_tui_geometry(&cols, &rows, NULL, NULL);
    tui_rect area = { 1, 2, cols - 2, rows - 3 };
    int filling = 0, settled = 0, layouts = 0, shown = -1, due = row_ms, after = 0;
    uint32_t serial0 = 0, serial = 0;
    for (int i = 0; after < 60 * row_ms / FRAME_MS; i++) {
        for (due += FRAME_MS; due >= row_ms; due -= row_ms) feed_row();
        ls_shim_time_advance(FRAME_MS * 1000);
        tui_frame_begin(sf);
        ls_scr_p25.draw(sf, area);
        const int cells = ls_tui_present();
        ls_wf_stats_t st;
        ls_wf_stats(&st);
        const bool layout = st.rows != shown;
        shown = st.rows;
        if (st.hist_rows >= LS_WF_ROWS_MAX) after++;
        const uint16_t *src = NULL;
        LS_CHECK(ls_tui_image_now(NULL, &src, NULL, NULL, i == 10 ? &serial0 : &serial));
        if (i < 10) continue;                   /* the page opening */
        if (layout) layouts++;
        if (after < 2) filling = cells > filling ? cells : filling;
        else settled = cells > settled ? cells : settled;
    }
    printf("    landscape signal page in pixels, a row in %d ms: worst %d cells a frame filling (%d layouts), %d settled\n",
           row_ms, filling, layouts, settled);
    LS_CHECK_MSG(serial != serial0, "the pixel history did not move");
    LS_CHECK_MSG(settled > 0 && settled < 600, "pushed %d cells a frame", settled);
    LS_CHECK_MSG(filling > 0 && filling < 600, "pushed %d cells a frame while filling", filling);
    LS_CHECK_MSG(layouts == 0, "waterfall height changed %d times after opening", layouts);
    s_period_ms = 0;
    pin_grain(LS_WF_GRAIN_ASCII);
    ls_scr_p25.key(LS_TK_CHAR, '2'); /* SPECTRUM toggles: put it back */
    ls_tui_end();
}
LS_CASE(the_landscape_signal_page_in_pixels_pushes_a_fraction)
{
    pixels_from_empty(40, 0);           /* a receiver's own rows */
    pixels_from_empty(1000, 1000);      /* a sweep's */
}

LS_CASE(settled_bottom_grip_stays_on_the_glass_during_live_redraw)
{
    const int corner = ls_tui_corner_radius();
    const bool daylight = ls_tui_daylight();
    ls_tui_set_corner_radius(72);
    ls_tui_shell_handle(false);
    LS_CHECK(ls_tui_begin(NATIVE_W, NATIVE_H));
    tui_surface *sf = ls_tui_surface();
    tui_frame_begin(sf);
    ls_tui_present();
    const size_t bottom = (NATIVE_H - 8u) * NATIVE_W;
    uint16_t ground[8 * NATIVE_W];
    memcpy(ground, g_fb + bottom, sizeof(ground));

    ls_tui_shell_handle(true);
    ls_tui_present();
    size_t grip = 0;
    while (grip < sizeof(ground) / sizeof(*ground) && g_fb[bottom + grip] == ground[grip]) grip++;
    LS_CHECK(grip < sizeof(ground) / sizeof(*ground));
    uint16_t *pixel = &g_fb[bottom + grip];
    const uint16_t coloured = *pixel;
    /* A different pixel exposes any rewrite even if the final grip would
       otherwise look identical before and after a present. */
    *pixel ^= 1;
    const uint16_t probe = *pixel;
    LS_EQ_INT(ls_tui_present(), 0);
    LS_EQ_INT(*pixel, probe);

    uint16_t picture[4] = {0xf800, 0xf800, 0xf800, 0xf800};
    for (uint32_t serial = 1; serial <= 3; serial++) {
        tui_frame_begin(sf);
        sf->back[sf->w + 2] = (tui_cell){'A' + serial, 0x17};
        picture[0] ^= 0x07e0;
        ls_tui_image(tui_rect_make(2, 3, 2, 2), picture, 2, 2, serial);
        if (serial == 2) ls_tui_invalidate();
        LS_CHECK(ls_tui_present() > 0);
        LS_EQ_INT(*pixel, probe);
    }

    ls_tui_shell_handle(false);
    ls_tui_present();
    LS_CHECK(!memcmp(ground, g_fb + bottom, sizeof(ground)));
    ls_tui_shell_handle(true);
    ls_tui_present();
    LS_EQ_INT(*pixel, coloured);
    ls_tui_set_daylight(!daylight);
    ls_tui_present();
    LS_EQ_INT(*pixel, ls_tui_ink565(ls_slide_bar_colour(TUI_YELLOW, false, true)));
    ls_tui_shell_handle(false);
    ls_tui_present();
    LS_EQ_INT(*pixel, ls_tui_ink565(TUI_BLACK));
    ls_tui_end();
    ls_tui_set_corner_radius(corner);
    ls_tui_set_daylight(daylight);
}

LS_CASE(open_and_moving_tray_publish_only_completed_frames)
{
    LS_CHECK(ls_tui_begin(NATIVE_W, NATIVE_H));
    tui_surface *sf = ls_tui_surface();
    tui_frame_begin(sf);
    ls_tui_present();

    /* Open, start a live redraw beneath the settled tray, move the hem twice,
       and close. The clock probe sees the compositor between raster and flush. */
    for (int frame = 0; frame < 5; frame++) {
        tui_frame_begin(sf);
        sf->back[sf->w + 2] = (tui_cell){'A' + frame, 0x17};
        uint16_t picture[4] = {0xf800 + frame, 0x07e0, 0x001f, 0xffff};
        ls_tui_image(tui_rect_make(2, 3, 2, 2), picture, 2, 2, 1 + frame);
        if (frame < 4) {
            const int height = frame < 2 ? 8 : 10 - frame;
            const int shift = frame < 2 ? 0 : frame;
            const int finger = frame < 2 ? -1 : NATIVE_W / 2;
            ls_tui_slide_rows(tui_rect_make(1, sf->h - height, sf->w - 2, height),
                              shift, finger, frame < 2 ? 0 : 17 * frame, true, 0, 1);
            ls_tui_tray_note(0);
        }
        if (frame == 1) ls_tui_invalidate();
        memcpy(g_before, g_fb, sizeof(g_fb));
        g_publishes = 0;
        g_early_write = false;
        g_watch = true;
        ls_tui_present();
        g_watch = false;
        LS_CHECK_MSG(!g_early_write, "frame %d wrote to glass before publication", frame);
        LS_EQ_INT(g_publishes, 1);
        LS_CHECK(memcmp(g_fb, g_before, sizeof(g_fb)));
    }
    ls_tui_end();
}

/* Virtual geometry remains available without a persistent pixel reservation. */
LS_CASE(cells_only_panel_presents_and_samples_without_framebuffer)
{
    g_cells_only = true;
    LS_CHECK(ls_tui_begin(NATIVE_W, NATIVE_H));
    ls_tui_set_pixels_off(true);
    tui_surface *sf = ls_tui_surface();
    tui_frame_begin(sf);
    sf->back[0] = (tui_cell){'Q', 0x17};
    LS_CHECK(ls_tui_present() > 0);
    LS_EQ_INT(sf->front[0].ch, 'Q');
    LS_EQ_INT(ls_tui_present(), 0);
    /* An actual app image remains the source even though pixels are absent. */
    uint16_t image[16] = {0xf800, 0x07e0, 0x001f};
    tui_rect area = {1, 2, 2, 2};
    ls_tui_image(area, image, 4, 4, 1);
    ls_tui_present();
    const uint16_t *src = NULL;
    LS_CHECK(ls_tui_image_now(NULL, &src, NULL, NULL, NULL));
    LS_CHECK(src == image);
    ls_tui_reserve(area);
    ls_tui_blit_rgb565(area, image, 4, 4); /* no writes through NULL */
    ls_tui_reserve(tui_rect_make(0, 0, 0, 0));
    g_cells_only = false; /* lend a destination for the on-demand frame */
    ls_tui_set_pixels_off(false);
    LS_CHECK(ls_tui_present() > 0);
    ls_tui_set_pixels_off(true);
    g_cells_only = true;
    LS_EQ_INT(ls_tui_present(), 0);
    ls_tui_end();
    g_cells_only = false;
    ls_tui_set_pixels_off(false);
}
