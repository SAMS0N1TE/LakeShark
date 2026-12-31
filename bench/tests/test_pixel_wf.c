/* LS_TEST_SOURCES: ls_pixel_wf.c and ls_tui.c with the panel stubbed.

   The pixel waterfall's per-frame work is bounded, and the cheap path is
   exact: after any number of frames that moved the picture on the glass,
   the framebuffer is pixel for pixel what drawing every cell from the
   source gives. */
#include "ls_test.h"
#include "ls_tui.h"
#include "ls_panel.h"
#include "ls_pixel_wf.h"
#include "ls_pull.h"
#include "ls_hills.h"
#include "ls_slide.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint16_t g_fb[568 * 1232];
static unsigned flushed_rows, flush_calls;
bool ls_tui_is_square(void) { return false; }
bool ls_panel_fb(ls_panel_fb_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->pixels = g_fb;
    out->width = 568;
    out->height = 1232;
    return true;
}
void ls_panel_fb_present(void) {}
void ls_panel_fb_present_rows(int y0, int y1) {
    LS_CHECK(y0 >= 0 && y1 <= 1232 && y1 > y0);
    flushed_rows += y1 - y0; flush_calls++;
}

static const ls_pwf_stop_t STOPS[] = {{0, 0, 0, 0}, {80, 0, 40, 200}, {160, 0, 220, 90},
                                      {220, 250, 220, 0}, {255, 255, 255, 255}};

LS_CASE(colour_setup_tracks_contents_range_count_and_large_palettes)
{
    ls_pwf_t p = {0};
    ls_pwf_stop_t stops[17];
    for (int n = 1; n <= 17; n++) {
        for (int i = 0; i < n; i++)
            stops[i] = (ls_pwf_stop_t){(uint8_t)(i * 255 / (n > 1 ? n - 1 : 1)),
                                      (uint8_t)(i * 51), (uint8_t)(255 - i * 9), (uint8_t)(i * 17)};
        for (int change = 0; change < 8; change++) {
            const float lo = change == 1 ? -40 : change == 2 ? 40 : 0;
            const float hi = change == 3 ? 128 : change == 4 ? 0 : 255;
            /* Same storage, changed fields: retaining only the pointer loses
               live theme/palette updates from the RF caller's stack. */
            if (change >= 5) {
                stops[n / 2].r ^= 0xff;
                stops[n / 2].g ^= 0x55;
                stops[n / 2].b ^= 0xaa;
            }
            ls_pwf_t cold = {0};
            ls_pwf_colours(&cold, stops, n, lo, hi);
            uint16_t previous[256];
            memcpy(previous, p.lut, sizeof(previous));
            p.redraw = false;
            ls_pwf_colours(&p, stops, n, lo, hi);
            LS_CHECK(!memcmp(p.lut, cold.lut, sizeof(p.lut)));
            LS_EQ_INT(p.redraw, memcmp(previous, cold.lut, sizeof(previous)) != 0);
            p.redraw = false;
            ls_pwf_colours(&p, stops, n, lo, hi);
            LS_CHECK(!p.redraw && !memcmp(p.lut, cold.lut, sizeof(p.lut)));
        }
    }
    /* Stop positions can change without changing their number or address. */
    ls_pwf_colours(&p, STOPS, 5, 0, 255);
    memcpy(stops, STOPS, sizeof(STOPS));
    stops[1].at++;
    ls_pwf_t cold = {0};
    ls_pwf_colours(&cold, stops, 5, 0, 255);
    ls_pwf_colours(&p, stops, 5, 0, 255);
    LS_CHECK(!memcmp(p.lut, cold.lut, sizeof(p.lut)));
}
static uint32_t s_line;
/* A line that differs from every other: a moving tone over a textured floor. */
static void push(ls_pwf_t *p)
{
    uint8_t *line = ls_pwf_push(p);
    for (int k = 0; k < p->bins; k++)
        line[k] = (uint8_t)((k * 7 + s_line * 13) % 90);
    line[(s_line * 3) % p->bins] = 250;
    s_line++;
}
static void frame(ls_pwf_t *p, tui_rect cells, int lines, int64_t *now)
{
    tui_surface *sf = ls_tui_surface();
    for (int i = 0; i < lines; i++) push(p);
    *now += 40000;
    ls_pwf_compose(p, *now, 33000);
    tui_frame_begin(sf);
    ls_pwf_show(p, sf, cells);
    ls_tui_present();
}
static uint16_t *snapshot(void)
{
    uint16_t *copy = malloc(sizeof(g_fb));
    if (copy) memcpy(copy, g_fb, sizeof(g_fb));
    return copy;
}

/* Run `frames` frames of `lines` new lines each in one orientation and
   flow, and hold the moved glass to a full redraw. */
static void exact_and_bounded(bool landscape, bool cw, ls_pwf_flow_t flow, int lines)
{
    ls_tui_set_rotation_cw(cw);
    LS_CHECK(landscape ? ls_tui_begin(1232, 568) : ls_tui_begin(568, 1232));
    int cols, rows, cwid, chgt;
    ls_tui_geometry(&cols, &rows, &cwid, &chgt);
    const tui_rect cells = landscape ? tui_rect_make(6, 3, cols - 40, rows - 8)
                                     : tui_rect_make(4, 10, cols - 8, 30);
    ls_pwf_t p;
    memset(&p, 0, sizeof(p));
    LS_CHECK(ls_pwf_size(&p, flow, cells.w * cwid, cells.h * chgt, 300));
    ls_pwf_colours(&p, STOPS, 5, 0, 255);
    int64_t now = 0;
    s_line = 0;
    for (int i = 0; i < 4; i++) frame(&p, cells, lines, &now);
    /* A clean present between new rows must preserve the ring's shown-state,
       so the next row can still use the exact framebuffer shift path. */
    now += 40000;
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    LS_EQ_INT(ls_tui_present(), 0);
    /* Steady state: only the cells the new lines land in are drawn, and only
       the new lines are turned into pixels. */
    const int per_line = flow == LS_PWF_LEFT ? cwid : chgt;
    const int edge = flow == LS_PWF_LEFT ? cells.h : cells.w;
    const int want = edge * ((lines + per_line - 1) / per_line + 1);
    int worst = 0;
    for (int i = 0; i < 40; i++) {
        frame(&p, cells, lines, &now);
        uint32_t us; int drawn;
        ls_tui_last_cost(&us, &drawn);
        if (drawn > worst) worst = drawn;
        LS_EQ_INT((int)p.stat_px, lines * p.freq_px);
        uint32_t copied, flushed;
        ls_tui_last_traffic(&copied, &flushed);
        LS_EQ_UINT(copied, (uint32_t)p.w * p.h * 2);
        LS_EQ_UINT(flushed, (uint32_t)(landscape ? p.w : p.h) * 568 * 2);
        if (i == 0 && flow == LS_PWF_DOWN)
            printf("    %s %dx%d, %d new rows: compose=%lu B copy=%lu B flush=%lu B; at 10 Hz copy=%lu B/s flush=%lu B/s\n",
                   landscape ? (cw ? "CW" : "CCW") : "portrait", p.w, p.h, lines,
                   (unsigned long)p.stat_px * 2, (unsigned long)copied, (unsigned long)flushed,
                   (unsigned long)copied * 10, (unsigned long)flushed * 10);
    }
    LS_CHECK_MSG(worst <= want, "%s %s: %d cells drawn a frame, bound %d of %d",
                 landscape ? (cw ? "landscape cw" : "landscape ccw") : "portrait",
                 flow == LS_PWF_LEFT ? "LEFT" : "DOWN", worst, want, cells.w * cells.h);
    uint16_t *moved = snapshot();
    ls_tui_invalidate();
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    ls_tui_present();
    LS_CHECK(moved && !memcmp(moved, g_fb, sizeof(g_fb)));
    free(moved);
    ls_pwf_free(&p);
    ls_tui_end();
    ls_tui_set_rotation_cw(true);
}
/* The trace over a picture: only what moved in it is written, and the glass
   holds what drawing all of it gives. Letters, the marks, a clean frame and
   the bars kept in the cells for a reader without pixels are in the way. */
static void trace_exact(bool landscape, bool cw)
{
    ls_tui_set_rotation_cw(cw);
    LS_CHECK(landscape ? ls_tui_begin(1232, 568) : ls_tui_begin(568, 1232));
    int cols, rows, cwid, chgt;
    ls_tui_geometry(&cols, &rows, &cwid, &chgt);
    const tui_rect r = tui_rect_make(3, 4, cols - 6, 9);
    const int w = r.w * cwid, h = r.h * chgt;
    unsigned seed = 5;
    int level[1600] = {0};
    for (int f = 0; f < 60; f++) {
        for (int pass = 0; pass < 2; pass++) {
            tui_surface *sf = ls_tui_surface();
            uint16_t *moved = pass ? snapshot() : NULL;
            if (pass) ls_tui_invalidate();
            tui_frame_begin(sf);
            ls_tui_plot_t *p = ls_tui_plot(r, w, h);
            LS_CHECK(p != NULL);
            if (!p) return;
            p->ground = 0; p->grid = 0x1234; p->peak = 0xffff; p->mark_colour = 0xfe00;
            for (int i = 0; i < 4; i++) p->grid_y[i] = (int16_t)(i < 3 ? 20 + 40 * i : -1);
            p->dial = (int16_t)(w / 3 + f / 20); p->mark = (int16_t)(w / 2); p->slim = f >= 30;
            for (int y = 0; y < h; y++) { p->line[y] = (uint16_t)(0x8000 + y); p->fill[y] = (uint16_t)(0x4000 + y); }
            for (int x = 0; x < w; x++) {
                if (!pass && f % 5) {           /* every fifth frame nothing is new */
                    seed = seed * 1664525u + 1013904223u;
                    level[x] = f % 7 == 3 ? h : (int)((seed >> 16) % (unsigned)(x % 3 ? 12 : h));
                }
                const int top = h - 2 - level[x] < 0 ? 0 : h - 2 - level[x];
                p->col[x] = (ls_tui_plot_col_t){(int16_t)top, (int16_t)(top + 3 > h ? h : top + 3),
                    (int16_t)(top > 9 ? top - 9 : 0), (int16_t)(top > 9 ? top - 8 : 0)};
            }
            for (int y = 0; y < r.h; y++)
                for (int x = 0; x < r.w; x++) {
                    tui_cell *c = &sf->back[(r.y + y) * sf->w + r.x + x];
                    c->face = TUI_PLOT;
                    if (y == 2 && x < 4) { c->ch = 'A' + x; c->attr = 7; c->face = TUI_PLOT_TEXT; }
                    else if ((x + f) % 5 == y % 5) c->ch = '#';
                }
            tui_put_str(sf, tui_rect_make(0, 0, cols, rows), 3, r.y + r.h, f & 8 ? "433.920" : "162.550", 7);
            ls_tui_present();
            if (pass) {
                LS_CHECK_MSG(moved && !memcmp(moved, g_fb, sizeof(g_fb)), "frame %d differs", f);
            }
            free(moved);
        }
    }
    ls_tui_end();
    ls_tui_set_rotation_cw(true);
}
LS_CASE(a_trace_moves_exactly_portrait){trace_exact(false, true);}
LS_CASE(a_trace_moves_exactly_landscape){trace_exact(true, true);}
LS_CASE(a_trace_moves_exactly_the_other_way_round){trace_exact(true, false);}
LS_CASE(left_portrait_moves_exactly){exact_and_bounded(false, true, LS_PWF_LEFT, 4);}
LS_CASE(left_landscape_cw_moves_exactly){exact_and_bounded(true, true, LS_PWF_LEFT, 4);}
LS_CASE(left_landscape_ccw_moves_exactly){exact_and_bounded(true, false, LS_PWF_LEFT, 3);}
LS_CASE(down_portrait_moves_exactly){exact_and_bounded(false, true, LS_PWF_DOWN, 2);}
LS_CASE(down_landscape_cw_moves_exactly){exact_and_bounded(true, true, LS_PWF_DOWN, 1);}
LS_CASE(down_landscape_ccw_moves_exactly){exact_and_bounded(true, false, LS_PWF_DOWN, 5);}

static void check_pull_gaps(int width, int height, bool clockwise)
{
    ls_tui_set_rotation_cw(clockwise);
    LS_CHECK(ls_tui_begin(width,height));
    int cols,rows,cw,ch;
    ls_tui_geometry(&cols,&rows,&cw,&ch);
    int ox,oy;
    ls_tui_inset(&ox,&oy);
    const tui_rect picture=tui_rect_make(2,3,cols-4,rows-6);
    const tui_rect pane=tui_rect_make(picture.x,picture.y+picture.h-1,picture.w,1);
    ls_pwf_t p={0};
    LS_CHECK(ls_pwf_size(&p,LS_PWF_DOWN,picture.w*cw,picture.h*ch,300));
    ls_pwf_colours(&p,STOPS,5,0,255);
    int64_t now=0;
    for (int i=0;i<4;i++) frame(&p,picture,2,&now);
    uint16_t *with_hem=snapshot();
    LS_CHECK(with_hem);
    if (!with_hem) return;

    for (int finger=1;finger<=3;finger++) {
        for (int travel=10;travel<=40;travel+=10) {
            ls_tui_slide_rows(pane,0,pane.x*cw+pane.w*cw*finger/4,travel,travel>10,0,0);
            frame(&p,picture,2,&now);
            memcpy(with_hem,g_fb,sizeof(g_fb));
            ls_tui_present();

            const int base=oy+(pane.y+1)*ch;
            const int first=ox%cw, end=first+(width-first)/cw*cw;
            int first_painted=width, last_painted=-1;
            int painted=0, wrong=0;
            for (int y=0;y<height;y++) {
                for (int x=0;x<width;x++) {
                    const int i=width<height?y*568+x:clockwise?(width-1-x)*568+y:x*568+height-1-y;
                    if (with_hem[i]==g_fb[i]) continue;
                    const int gap=(x-first)%cw;
                    if (x<first || x>=end || gap<LS_HEM_GAP ||
                        gap>=cw-LS_HEM_GAP || y>=base || y<base-(height*7+30)/60)
                        wrong++;
                    if (x<first_painted) first_painted=x;
                    if (x>last_painted) last_painted=x;
                    painted++;
                }
            }
            LS_EQ_INT(wrong,0);
            LS_CHECK(painted>0);
            LS_EQ_INT(first_painted,first+LS_HEM_GAP);
            LS_EQ_INT(last_painted,end-LS_HEM_GAP-1);
            memcpy(with_hem,g_fb,sizeof(g_fb));
            ls_tui_invalidate();
            ls_tui_present();
            LS_CHECK(!memcmp(with_hem,g_fb,sizeof(g_fb)));
        }
    }
    free(with_hem);
    ls_pwf_free(&p);
    ls_tui_end();
    ls_tui_set_rotation_cw(true);
}

LS_CASE(pull_hem_preserves_gaps_and_restores_the_moving_picture)
{
    check_pull_gaps(568,1232,true);
    check_pull_gaps(1232,568,true);
    check_pull_gaps(1232,568,false);
}

static void paint_held_tray(tui_rect pane, uint8_t above)
{
    tui_surface *sf=ls_tui_surface();
    tui_frame_begin(sf);
    tui_fill(sf,tui_rect_make(pane.x,pane.y+1,pane.w,pane.h-1),' ',
             TUI_ATTR(TUI_WHITE,TUI_BLUE));
    tui_fill(sf,tui_rect_make(pane.x+2,pane.y,1,1),' ',TUI_ATTR(TUI_WHITE,above));
    int cw;
    ls_tui_geometry(NULL,NULL,&cw,NULL);
    ls_tui_slide_rows(pane,5,(pane.x+pane.w/2)*cw,40,true,0,0);
}

LS_CASE(stationary_fractional_tray_preserves_pixels_outside_the_updated_cells)
{
    LS_CHECK(ls_tui_begin(568,1232));
    const tui_rect pane=tui_rect_make(2,25,26,6);
    paint_held_tray(pane,TUI_RED);
    ls_tui_present();

    paint_held_tray(pane,TUI_RED);
    LS_EQ_INT(ls_tui_present(),0);
    uint32_t flushed;
    ls_tui_last_traffic(NULL,&flushed);
    LS_EQ_UINT(flushed,0);

    paint_held_tray(pane,TUI_GREEN);
    const int repainted=ls_tui_present();
    LS_CHECK(repainted>=2 && repainted<pane.w);
    uint16_t *incremental=snapshot();
    ls_tui_invalidate();
    paint_held_tray(pane,TUI_GREEN);
    ls_tui_present();
    LS_CHECK(incremental && !memcmp(incremental,g_fb,sizeof(g_fb)));
    free(incremental);
    ls_tui_end();
}

LS_CASE(clean_present_preserves_ring_and_overlay_forces_repaint)
{
    LS_CHECK(ls_tui_begin(568, 1232));
    int cols, rows, cw, ch;
    ls_tui_geometry(&cols, &rows, &cw, &ch);
    const tui_rect cells = tui_rect_make(4, 10, cols - 8, 30);
    ls_pwf_t p = {0};
    LS_CHECK(ls_pwf_size(&p, LS_PWF_DOWN, cells.w * cw, cells.h * ch, 300));
    ls_pwf_colours(&p, STOPS, 5, 0, 255);
    int64_t now = 0;
    for (int i = 0; i < 4; i++) frame(&p, cells, 2, &now);

    /* Holding the same serial is an inactive/clean waterfall present. */
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    LS_EQ_INT(ls_tui_present(), 0);

    /* Leaving the waterfall clears its cell region; reentering with the same
       image serial restores the baseline without requiring a new IQ row. */
    tui_frame_begin(ls_tui_surface());
    tui_put_char(ls_tui_surface(), tui_surface_rect(ls_tui_surface()), 2, 2, 'H', 7);
    LS_CHECK(ls_tui_present() >= cells.w * cells.h);
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    LS_CHECK(ls_tui_present() >= cells.w * cells.h);

    /* A cell drawn over the ring invalidates its shift baseline. */
    push(&p); now += 40000; ls_pwf_compose(&p, now, 33000);
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    tui_put_char(ls_tui_surface(), cells, cells.x + 2, cells.y + 2, 'X', 7);
    ls_tui_present();

    /* The next new row restores image cells but must repaint before shifting. */
    push(&p); now += 40000; ls_pwf_compose(&p, now, 33000);
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    ls_tui_present();
    uint32_t copied, flushed; ls_tui_last_traffic(&copied, &flushed);
    uint32_t us; int drawn; ls_tui_last_cost(&us, &drawn);
    LS_CHECK(drawn >= cells.w * cells.h);

    /* Once the complete image is back, the following row may shift exactly. */
    push(&p); now += 40000; ls_pwf_compose(&p, now, 33000);
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    ls_tui_present();
    ls_tui_last_traffic(&copied, &flushed);
    ls_tui_last_cost(&us, &drawn);
    LS_CHECK(drawn < cells.w * cells.h / 4);
    LS_EQ_UINT(copied, (uint32_t)p.w * p.h * 2);

    ls_pwf_free(&p);
    ls_tui_end();
}

LS_CASE(iq_cadence_coalesces_even_more_than_a_ring){
    ls_pwf_t p = {0};
    LS_CHECK(ls_pwf_size(&p, LS_PWF_DOWN, 40, 12, 30));
    ls_pwf_colours(&p, STOPS, 5, 0, 255);
    ls_pwf_compose(&p, 100000, 100000);
    const uint32_t serial = p.serial;
    for (int i = 0; i < 30; i++) push(&p);
    ls_pwf_compose(&p, 199999, 100000);
    LS_EQ_UINT(p.serial, serial); LS_EQ_UINT(p.stat_px, 0);
    ls_pwf_compose(&p, 200000, 100000);
    LS_EQ_UINT(p.serial, serial + 1); LS_EQ_UINT(p.stat_px, 40 * 12);
    uint16_t expected[40 * 12]; memcpy(expected, p.img, sizeof(expected));
    p.redraw = true;
    ls_pwf_compose(&p, 200001, 100000);
    LS_CHECK(!memcmp(expected, p.img, sizeof(expected)));
    ls_pwf_free(&p);
}

LS_CASE(present_skips_clean_rows_between_changes){
    LS_CHECK(ls_tui_begin(568, 1232));
    tui_surface *sf = ls_tui_surface();
    tui_frame_begin(sf); ls_tui_present();
    int cols, rows, cw, ch; ls_tui_geometry(&cols, &rows, &cw, &ch);
    tui_frame_begin(sf);
    tui_put_char(sf, tui_surface_rect(sf), 8, 8, 'A', 7);
    tui_put_char(sf, tui_surface_rect(sf), 8, 38, 'B', 7);
    flushed_rows = flush_calls = 0;
    ls_tui_present();
    LS_EQ_UINT(flush_calls, 2); LS_EQ_UINT(flushed_rows, 2 * ch);
    uint32_t copied, flushed; ls_tui_last_traffic(&copied, &flushed);
    LS_EQ_UINT(flushed, 2 * ch * 568 * 2);
    ls_tui_end();
}

/* A change of colours redraws everything, and is still exact afterwards. */
LS_CASE(new_colours_draw_every_cell_then_move_again){
    LS_CHECK(ls_tui_begin(568, 1232));
    int cols, rows, cwid, chgt;
    ls_tui_geometry(&cols, &rows, &cwid, &chgt);
    const tui_rect cells = tui_rect_make(4, 10, cols - 8, 30);
    ls_pwf_t p;
    memset(&p, 0, sizeof(p));
    LS_CHECK(ls_pwf_size(&p, LS_PWF_LEFT, cells.w * cwid, cells.h * chgt, 300));
    ls_pwf_colours(&p, STOPS, 5, 0, 255);
    int64_t now = 0;
    for (int i = 0; i < 5; i++) frame(&p, cells, 4, &now);
    ls_pwf_colours(&p, STOPS, 5, 40, 200);
    frame(&p, cells, 4, &now);
    uint32_t us; int drawn;
    ls_tui_last_cost(&us, &drawn);
    LS_CHECK(drawn >= cells.w * cells.h);
    for (int i = 0; i < 3; i++) frame(&p, cells, 4, &now);
    ls_tui_last_cost(&us, &drawn);
    LS_CHECK(drawn <= cells.h * 2);
    uint16_t *moved = snapshot();
    ls_tui_invalidate();
    tui_frame_begin(ls_tui_surface());
    ls_pwf_show(&p, ls_tui_surface(), cells);
    ls_tui_present();
    LS_CHECK(moved && !memcmp(moved, g_fb, sizeof(g_fb)));
    free(moved);
    ls_pwf_free(&p);
    ls_tui_end();
}

/* The time a frame takes, against the old way of drawing every cell of the
   picture from the source. The board's 27 ms present was the full draw. */
static double frames_ms(bool full, int n)
{
    LS_CHECK(ls_tui_begin(568, 1232));
    int cols, rows, cwid, chgt;
    ls_tui_geometry(&cols, &rows, &cwid, &chgt);
    const tui_rect cells = tui_rect_make(3, 10, 46, 30);
    ls_pwf_t p;
    memset(&p, 0, sizeof(p));
    ls_pwf_size(&p, LS_PWF_LEFT, cells.w * cwid, cells.h * chgt, 1024);
    ls_pwf_colours(&p, STOPS, 5, 0, 255);
    int64_t now = 0;
    for (int i = 0; i < 3; i++) frame(&p, cells, 4, &now);
    const clock_t t0 = clock();
    for (int i = 0; i < n; i++) {
        if (full) ls_pwf_axis_changed(&p);
        frame(&p, cells, 4, &now);
    }
    const double ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC / n;
    ls_pwf_free(&p);
    ls_tui_end();
    return ms;
}
LS_CASE(a_moving_frame_costs_a_fraction_of_a_full_draw){
    const double moving = frames_ms(false, 200), full = frames_ms(true, 200);
    printf("    460x510 waterfall, 4 lines a frame: %.3f ms moving, %.3f ms full\n",
           moving, full);
    LS_CHECK_MSG(moving * 3.0 < full, "moving %.3f ms vs full %.3f ms", moving, full);
}

#include "switch_budget.h"
LS_CASE(reserved_waterfall_resizes_without_allocating_or_showing_old_rows)
{
    ls_pwf_t p = {0};
    LS_CHECK(ls_pwf_reserve(&p, 568u * 1232, 1232u * 256, 1232));
    uint16_t *image = p.img;
    switch_budget_begin();
    for (int i = 0; i < 4; ++i) {
        LS_CHECK(ls_pwf_size(&p, LS_PWF_DOWN, i & 1 ? 1100 : 520, i & 1 ? 400 : 1000, 256));
        memset(p.hist, 255, p.hist_capacity);
        LS_EQ_INT(p.filled, 0);
        ls_pwf_compose(&p, 1000000 + i * 100000, 0);
        LS_CHECK(p.img == image);
        for (int k = 0; k < p.w * p.h; ++k) LS_EQ_INT(p.img[k], p.lut[0]);
    }
    LS_EQ_UINT(switch_budget_end(), 0);
    ls_pwf_free(&p);
}

/* Idle cadence: the renderer reports a present that changed nothing, and
   the gate slows only after a run of identical frames with nothing busy. */
#include "ls_tui_idle.h"

LS_CASE(idle_present_is_clean_only_when_nothing_changed)
{
    LS_CHECK(ls_tui_begin(568, 1232));
    tui_surface *sf = ls_tui_surface();
    tui_frame_begin(sf);
    tui_put_char(sf, tui_surface_rect(sf), 3, 5, 'A', 7);
    ls_tui_present();
    LS_CHECK(!ls_tui_present_clean());
    for (int i = 0; i < 3; i++) {
        tui_frame_begin(sf);
        tui_put_char(sf, tui_surface_rect(sf), 3, 5, 'A', 7);
        LS_EQ_INT(ls_tui_present(), 0);
        LS_CHECK(ls_tui_present_clean());
    }
    tui_frame_begin(sf);
    tui_put_char(sf, tui_surface_rect(sf), 3, 5, 'B', 7);
    LS_CHECK(ls_tui_present() > 0);
    LS_CHECK(!ls_tui_present_clean());
}

LS_CASE(idle_gate_slows_after_a_run_and_wakes_at_once)
{
    ls_idle_t g = {0};
    int p = 0;
    for (int i = 0; i < LS_IDLE_AFTER - 1; i++) p = ls_idle_period(&g, true, false, 40);
    LS_EQ_INT(p, 40);
    p = ls_idle_period(&g, true, false, 40);
    LS_EQ_INT(p, LS_IDLE_SLOW_MS);
    LS_EQ_INT(ls_idle_period(&g, true, false, 40), LS_IDLE_SLOW_MS);
    /* One changed frame: the change frame itself is paced fast, a few fast
       frames follow, then slow again. Two changes in a row are full rate. */
    LS_EQ_INT(ls_idle_period(&g, false, false, 40), 40);
    for (int i = 0; i < LS_IDLE_SETTLE - 1; i++) LS_EQ_INT(ls_idle_period(&g, true, false, 40), 40);
    LS_EQ_INT(ls_idle_period(&g, true, false, 40), LS_IDLE_SLOW_MS);
    LS_EQ_INT(ls_idle_period(&g, false, false, 40), 40);
    LS_EQ_INT(ls_idle_period(&g, false, false, 40), 40);
    LS_EQ_INT(g.streak, 0);
    for (int i = 0; i < LS_IDLE_AFTER + 5; i++) p = ls_idle_period(&g, true, true, 40);
    LS_EQ_INT(p, 40);
    /* Input ends the run: the next frames are full rate for another run. */
    for (int i = 0; i < LS_IDLE_AFTER + 1; i++) p = ls_idle_period(&g, true, false, 40);
    LS_EQ_INT(p, LS_IDLE_SLOW_MS);
    ls_idle_wake(&g);
    LS_EQ_INT(g.wakes, 1);
    LS_EQ_INT(ls_idle_period(&g, true, false, 40), 40);
    /* A base period already slower than the idle tick is never made faster. */
    ls_idle_t h = {0};
    for (int i = 0; i < 2 * LS_IDLE_AFTER; i++) p = ls_idle_period(&h, true, false, 250);
    LS_EQ_INT(p, 250);
}

/* Single measurements across a pane: the trace over the picture and the
   picture itself have each of them in the same place, ends on the ends. */
LS_CASE(points_stand_where_the_trace_has_them)
{
    static ls_pwf_t p;
    LS_CHECK(ls_pwf_size(&p, LS_PWF_DOWN, 460, 34, 64));
    ls_pwf_axis_points(&p, 0, 63);
    for (int i = 0; i < 64; i++) {
        const int x = (i * 459 + 31) / 63, at = p.first[x] * 256 + p.last[x];
        LS_CHECK_MSG(abs(at - i * 256) <= 20, "point %d reads %d", i, at);
    }
    LS_EQ_INT(0, p.first[0] * 256 + p.last[0]);
    LS_EQ_INT(63 * 256, p.first[459] * 256 + p.last[459]);
    ls_pwf_free(&p);
}
/* Fewer marks than values: no narrow peak falls between two of them. */
LS_CASE(a_narrow_peak_is_on_every_trace)
{
    float v[96];
    for (int dots = 20; dots <= 192; dots += 7)
        for (int i = 0; i < 96; i++) {
            memset(v, 0, sizeof(v));
            v[i] = 1;
            float most = 0;
            for (int d = 0; d < dots; d++) { const float m = ls_hills_mark(v, 96, d, dots); if (m > most) most = m; }
            LS_CHECK_MSG(most > 0.49f, "value %d of 96 on %d marks shows %.2f", i, dots, (double)most);
        }
}
