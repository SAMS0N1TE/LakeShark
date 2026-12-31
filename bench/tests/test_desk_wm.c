/* The desk (components/apps/tui/desk): the router drawn into a window's own
   surface, taps that follow the window when it moves, and the window
   manager - open, raise, move, resize, minimize, maximize and close - with
   every PSRAM block it took given back. Menus open, cascade and close. */

#include "ls_test.h"
#include "tui_core.h"
#include "ls_tui_screen.h"
#include "ls_tui_ui.h"
#include "ls_tui_touch.h"
#include "ls_lap_sys.h"
#include "ls_theme.h"
#include "ls_app.h"
#include "ls_icons.h"
#include "desk/ls_desk.h"
#include "desk/ls_desk_priv.h"
#include "desk/ls_desk_host.h"
#include "ls_wireless.h"
#include "../../main/ble_hid.h"
#include "esp_timer.h"

#include <string.h>
/* The NXDN page reads the tuned P25 frequency. */
uint32_t s_tune_freq_hz;

/* ---------------------------------------------------------------- stubs -- */

static int s_cols = 160, s_rows = 45;
void ls_slide_want(int side) { (void)side; }          /* the slide sheets, not linked here */
void ls_tui_image(tui_rect cells, const uint16_t *src, int w, int h, uint32_t serial) { (void)cells; (void)src; (void)w; (void)h; (void)serial; }
bool ls_tui_image_now(tui_rect *cells, const uint16_t **src, int *w, int *h, uint32_t *serial) { (void)cells; (void)src; (void)w; (void)h; (void)serial; return false; }
ls_tui_plot_t *ls_tui_plot(tui_rect cells, int w, int h) { (void)cells; (void)w; (void)h; return NULL; }
void ls_tui_image_ring(tui_rect cells, const uint16_t *src, int w, int h, int x0, int y0, int dx, int dy, uint32_t serial) { (void)cells; (void)src; (void)w; (void)h; (void)x0; (void)y0; (void)dx; (void)dy; (void)serial; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = s_cols;
    if (rows) *rows = s_rows;
    if (cw) *cw = 10;
    if (ch) *ch = 17;
}
void ls_tui_invalidate(void) { }
void ls_tui_pointer_overlay(int col, int row) { (void)col; (void)row; }
int ls_tui_corner_pad(int row) { (void)row; return 0; }
bool ls_tui_cutout(tui_rect *cells) { if (cells) *cells = tui_rect_make(0, 0, 0, 0); return false; }
static const ls_tui_theme_t *s_active;
const ls_tui_theme_t *ls_tui_get_theme(void) { return s_active ? s_active : ls_tui_theme_at(0); }
void ls_tui_set_theme(const ls_tui_theme_t *t) { s_active = t; }
bool ls_tui_daylight(void) { return false; }
void ls_tui_last_cost(uint32_t *us, int *cells) { if (us) *us = 0; if (cells) *cells = 0; }
const char *dk_live_line(const ls_app_t *a, char *buf, size_t n) { (void)a; (void)buf; (void)n; return NULL; }
/* The board around the desk: a fixed sound state, nothing saved, no card. */
static int s_vol = 30; static bool s_mute; static int s_saved_theme = -1; static uint32_t s_saved_wp;
void ls_tui_glass(int col, int row) { (void)col; (void)row; }
bool ls_lap_api_inside(void) { return true; }
void ls_lap_system_frame(void) { }
void ls_lap_system_wake(void (*wake)(void)) { (void)wake; }
bool ls_lap_system_service(void) { return false; }
bool ls_lap_api_owns(const void *p, size_t n) { (void)p; (void)n; return true; }
bool ls_lap_api_readable(const void *p, size_t n) { (void)p; (void)n; return true; }
void ls_lap_av_set_wake(void (*wake)(void)) { (void)wake; }
void ls_lap_av_begin(void) { }
void ls_lap_av_end(void) { }
void ls_lap_peripheral_release_inputs(void) { }
bool ls_lap_av_service(void) { return false; }
uint32_t ls_lap_av_now(void) { return 0; }
void ls_lap_net_set_wake(void (*wake)(void)) { (void)wake; }
void ls_lap_net_begin(bool allowed) { (void)allowed; }
void ls_lap_net_end(void) { }
bool ls_lap_net_service(void) { return false; }
void ls_lap_radio_begin(const lap_app_t *app) { (void)app; }
void ls_lap_radio_end(void) { }
bool ls_lap_radio_service(void) { return false; }
void ls_lap_kit_begin(void) { }
void ls_lap_kit_end(void) { }
bool ls_tui_pixel_to_cell(int x,int y,int *col,int *row)
{ if(col)*col=x/10;if(row)*row=y/17;return x>=0 && y>=0; }
bool ls_tui_pixel_to_grid(int x,int y,int *gx,int *gy)
{ if(gx)*gx=x;if(gy)*gy=y;return true; }
const char *ls_desk_version(void) { return "test"; }
/* The desk's store and the rest of the board, as the host has none of it. */
static uint8_t s_store[4096]; static size_t s_store_n;
static bool s_store_keep;            /* a case that tests the store turns it on; the rest start as a new board */
size_t dk_sys_store_load(void *buf, size_t cap) { const size_t n = s_store_keep && s_store_n <= cap ? s_store_n : 0; memcpy(buf, s_store, n); return n; }
bool dk_sys_store_save(const void *buf, size_t len) { if (len > sizeof(s_store)) return false; memcpy(s_store, buf, len); s_store_n = len; return true; }
const char *dk_sys_card_root(void) { return "no-such-card"; }
bool dk_sys_open_file(const char *path) { (void)path; return false; }
bool dk_sys_console(const char *line) { (void)line; return false; }
void dk_sys_perf(dk_perf_t *o) { memset(o, 0, sizeof(*o)); }
int dk_cpl_count(void) { return 0; }
const dk_cpl_applet_t *dk_cpl_at(int i) { (void)i; return NULL; }
int  dk_sys_volume(void) { return s_vol; }
void dk_sys_set_volume(int p) { s_vol = p < 0 ? 0 : p > 100 ? 100 : p; }
bool dk_sys_muted(void) { return s_mute; }
void dk_sys_set_mute(bool on) { s_mute = on; }
int  dk_sys_bt(int *c) { if (c) *c = 0; return -1; }
int  dk_sys_time_source(void) { return 0; }
int  dk_sys_saved_theme(void) { return s_saved_theme; }
void dk_sys_save_theme(int t) { s_saved_theme = t; }
uint32_t dk_sys_saved_wallpaper(void) { return s_saved_wp; }
void dk_sys_save_wallpaper(uint32_t id) { s_saved_wp = id; }
static uint32_t s_words[24];
uint32_t dk_sys_saved_word(int s) { return s_words[s]; }
void dk_sys_save_word(int s, uint32_t v) { s_words[s] = v; }
int  dk_sys_wallpaper_files(char names[][40], int cap) { (void)names; (void)cap; return 0; }
bool dk_sys_load_wallpaper(const char *n, int mw, int mh, int fit, int fw, uint8_t g, uint16_t **px, int *w, int *h)
{ (void)n; (void)mw; (void)mh; (void)fit; (void)fw; (void)g; (void)px; (void)w; (void)h; return false; }
/* Where the desk said the window's surface sits. */
static const tui_surface *s_org_sf;
static int s_org_x = -1, s_org_y = -1, s_org_calls;
void ls_tui_set_origin(const tui_surface *sf, int dx, int dy)
{
    if (sf) { s_org_sf = sf; s_org_x = dx; s_org_y = dy; s_org_calls++; }
}
void ls_tui_follow_copy(const tui_surface *app, tui_rect at, tui_rect clip) { (void)app; (void)at; (void)clip; }

/* ---------------------------------------------------------- test apps -- */

static tui_rect s_win_area;
static bool s_win_wide;
static int s_win_hit = -2, s_keys, s_touches;
static ls_tk_t s_last_key;
static int s_wheel_col,s_wheel_row;
static void win_draw(tui_surface *sf, tui_rect a)
{
    s_win_area = a;
    ls_lap_sys_frame(a);
    s_win_wide = ls_tui_is_wide();
    static const ls_btn_t B[3] = { {"ONE", NULL, 0, false, false, false},
                                   {"TWO", NULL, 0, false, false, false},
                                   {"THREE", NULL, 0, false, false, false} };
    ls_btn_bar(sf, tui_rect_make(a.x, a.y + a.h - 3, a.w, 3), B, 3, -1);
}
static bool win_touch(int col, int row) { s_touches++; s_win_hit = ls_btn_hit(col, row); return s_win_hit >= 0; }
static bool win_key(ls_tk_t k, char ch) { (void)ch; s_keys++; s_last_key = k;
    ls_tui_pointer_cell(&s_wheel_col,&s_wheel_row); return k != LS_TK_ESC; }
static void plain_draw(tui_surface *sf, tui_rect a) { tui_put_str(sf, a, a.x + 1, a.y + 1, "PLAIN", TUI_DEFAULT_ATTR); }

static const ls_tui_screen_t SCR_HOME = { .name = "HOME", .hint = "home", .draw = plain_draw };
static const ls_tui_screen_t SCR_WIN = { .name = "WIN", .hint = "W hint", .draw = win_draw,
                                         .touch = win_touch, .key = win_key, .wheel = true };
static const ls_tui_screen_t SCR_PLAIN = { .name = "PLAIN", .hint = "P hint", .draw = plain_draw, .radio = "FM" };
static const ls_app_doc_t DOC = { .purpose = "A test window.", .records = LS_APP_RECORDS_NOTHING, .gps = LS_APP_GPS_UNUSED };
static const ls_app_t APP_HOME = { "home", "HOME", NULL, LS_ICON_SHARK, TUI_CYAN, LS_APP_MAIN, &SCR_HOME, NULL, &DOC, NULL };
static const ls_app_t APP_WIN = { "p25", "P25", NULL, LS_ICON_TOWER, TUI_GREEN, LS_APP_MAIN, &SCR_WIN, NULL, &DOC, NULL };
static const ls_app_t APP_PLAIN = { "fm", "FM", NULL, LS_ICON_WAVE, TUI_YELLOW, LS_APP_MAIN, &SCR_PLAIN, NULL, &DOC, NULL };

static tui_cell g_back[384 * 112], g_front[384 * 112];
static tui_surface g_sf;

static void frame(int cols, int rows)
{
    s_cols = cols; s_rows = rows;
    if (g_sf.w != cols || g_sf.h != rows) tui_surface_setup(&g_sf, g_back, g_front, cols, rows);
    ls_desk_draw(&g_sf);
}

static void setup(void)
{
    if (!ls_app_by_id("home")) {
        ls_app_register(&APP_HOME);
        ls_app_register(&APP_WIN);
        ls_app_register(&APP_PLAIN);
    }
    ls_desk_set_enabled(false);      /* closes any menu a case left open */
    ls_desk_set_enabled(true);
    ls_desk_close_all();
    frame(160, 45);
}

static void ptr(int kind, int button, int col, int row)
{
    ls_input_ev_t e = {.kind = (uint8_t)kind, .source = LS_ISRC_LOCAL, .button = (uint8_t)button,
                       .buttons = kind == LS_IEV_PTR_UP ? 0 : (uint8_t)(1u << button), .clicks = 1,
                       .col = (int16_t)col, .row = (int16_t)row};
    LS_CHECK(ls_desk_input(&e));
}
static void click(int col, int row) { ptr(LS_IEV_PTR_DOWN, LS_IBTN_LEFT, col, row); ptr(LS_IEV_PTR_UP, LS_IBTN_LEFT, col, row); }
static void key(ls_tk_t k)
{
    ls_input_ev_t e = {.kind = LS_IEV_KEY_DOWN, .source = LS_ISRC_LOCAL, .clicks = 1, .key = (uint16_t)k};
    LS_CHECK(ls_desk_input(&e));
}
static bool info(int id, ls_desk_win_info_t *o)
{
    for (int z = 0; ls_desk_window_at(z, o); z++) if (o->id == id) return true;
    return false;
}

static const char *lbl(int level, int row)
{
    const char *l = ls_desk_menu_label(level, row);
    return l ? l : "(none)";
}
#define LABEL_IS(level, row, want) LS_CHECK_MSG(!strcmp(lbl(level, row), want), "menu %d row %d is '%s', want '%s'", level, row, lbl(level, row), want)

/* -------------------------------------------------------------- cases -- */

/* The app runtime (ls_lap_api.c) is not in here; its clock is. */
uint32_t lap_millis(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

LS_CASE(the_router_lays_out_in_a_window_and_its_hit_rects_move_with_it)
{
    setup();
    const int id = ls_desk_open_app("p25");
    LS_CHECK(id > 0);
    frame(160, 45);
    ls_desk_win_info_t w;
    LS_CHECK(info(id, &w));
    LS_EQ_INT(100, w.cw); LS_EQ_INT(30, w.ch);          /* Medium: an app that names no minimum */
    LS_EQ_INT(LS_DESK_SIZE_MEDIUM, ls_desk_size(id));
    /* The app was laid out in its 100x30 surface, not the 160x45 grid, and
       told so by is_wide; its pixels are offset to the client's place. */
    LS_EQ_INT(0, s_win_area.x); LS_EQ_INT(0, s_win_area.y);
    LS_EQ_INT(100, s_win_area.w); LS_EQ_INT(30, s_win_area.h);
    LS_CHECK(s_win_wide);
    LS_EQ_INT(w.cx, s_org_x); LS_EQ_INT(w.cy, s_org_y);
    int bx, by, bw, bh;
    LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 1, &bx, &by, &bw, &bh));
    LS_CHECK_MSG(by >= 27 && by + bh <= 30, "button rows %d..%d are not the window's bottom", by, by + bh);
    /* The same button at two places: a tap in grid cells reaches it. */
    const int old_x = w.cx + bx + bw / 2, old_y = w.cy + by + bh / 2;
    s_win_hit = -2;
    click(old_x, old_y);
    LS_EQ_INT(1, s_win_hit);
    /* Down, and a little across: where the key was is still inside the window
       (desk toolbar keys are "[LABEL]" now, so the second one sits nearer the left). */
    ls_desk_move(id, w.x + 3, w.y + 7);
    frame(160, 45);
    LS_CHECK(info(id, &w));
    LS_EQ_INT(w.cx, s_org_x); LS_EQ_INT(w.cy, s_org_y);
    s_win_hit = -2;
    click(w.cx + bx + bw / 2, w.cy + by + bh / 2);
    LS_EQ_INT(1, s_win_hit);
    s_win_hit = -2;
    click(old_x, old_y);              /* where it was: now another part of the window */
    LS_CHECK(s_win_hit != 1);
    /* Keys reach the front app; the router's global ones do not act. */
    s_keys = 0;
    key(LS_TK_F2);
    LS_EQ_INT(1, s_keys);
    LS_EQ_INT(ls_tui_screen_index_of(&SCR_WIN), ls_tui_screen_current());
    /* An Esc the app does not take opens its window's menu. */
    key(LS_TK_ESC);
    LS_EQ_INT(1, ls_desk_menu_depth());
    LABEL_IS(0, 0, "Back");
    key(LS_TK_ESC);
    LS_EQ_INT(0, ls_desk_menu_depth());
    ls_desk_close_all();
    frame(160, 45);
    LS_EQ_INT(0, ls_desk_alloc_blocks());
}

LS_CASE(open_raise_move_minimize_maximize_close_and_nothing_leaks)
{
    setup();
    for (int round = 0; round < 3; round++) {
        if (round) setup();              /* a window opens where it was left: each round starts as a new board */
        const int a = ls_desk_open_app("p25");
        frame(160, 45);
        LS_EQ_INT(2, ls_desk_alloc_blocks());              /* the live surface, two grids */
        const int b = ls_desk_open_app("fm");
        frame(160, 45);
        LS_EQ_INT(2, ls_desk_window_count());
        LS_EQ_INT(b, ls_desk_front());
        ls_desk_win_info_t wa, wb;
        LS_CHECK(info(a, &wa) && info(b, &wb));
        LS_CHECK(wa.has_snapshot && !wa.front);            /* the back one keeps its frame */
        LS_EQ_INT(3, ls_desk_alloc_blocks());
        /* The same app again raises its window, it does not open another. */
        LS_EQ_INT(a, ls_desk_open_app("p25"));
        frame(160, 45);
        LS_EQ_INT(a, ls_desk_front());
        LS_CHECK(info(b, &wb) && wb.has_snapshot);
        LS_EQ_INT(4, ls_desk_alloc_blocks());
        /* Drag the title: the window follows every cell (live move). */
        LS_CHECK(info(a, &wa));
        ptr(LS_IEV_PTR_DOWN, LS_IBTN_LEFT, wa.x + 30, wa.y);
        ptr(LS_IEV_PTR_MOVE, LS_IBTN_LEFT, wa.x + 35, wa.y + 2);
        frame(160, 45);
        LS_CHECK(!ls_tui_touch_held(NULL, NULL, NULL, NULL));
        ls_desk_win_info_t still;
        LS_CHECK(info(a, &still));
        LS_EQ_INT(wa.x + 5, still.x); LS_EQ_INT(wa.y + 2, still.y);
        ptr(LS_IEV_PTR_MOVE, LS_IBTN_LEFT, wa.x + 40, wa.y + 3);
        ptr(LS_IEV_PTR_UP, LS_IBTN_LEFT, wa.x + 40, wa.y + 3);
        frame(160, 45);
        LS_CHECK(info(a, &still));
        LS_EQ_INT(wa.x + 10, still.x); LS_EQ_INT(wa.y + 3, still.y);
        /* No free size: a drag from the corner does nothing but the click on
           the grip (the corner cell itself) steps to the next preset, Large. */
        ptr(LS_IEV_PTR_DOWN, LS_IBTN_LEFT, still.x + still.w - 2, still.y + still.h - 1);
        ptr(LS_IEV_PTR_MOVE, LS_IBTN_LEFT, still.x + 20, still.y + 5);
        ptr(LS_IEV_PTR_UP, LS_IBTN_LEFT, still.x + 20, still.y + 5);
        frame(160, 45);
        LS_CHECK(info(a, &wa));
        LS_EQ_INT(102, wa.w); LS_EQ_INT(34, wa.h);
        click(wa.x + wa.w - 1, wa.y + wa.h - 1);
        frame(160, 45);
        LS_CHECK(info(a, &wa));
        LS_EQ_INT(122, wa.w); LS_EQ_INT(42, wa.h);     /* title, menu bar, 38 rows, status, frame */
        LS_EQ_INT(120, wa.cw); LS_EQ_INT(38, wa.ch);
        LS_CHECK(wa.x >= 0 && wa.x + wa.w <= 160 && wa.y >= 0 && wa.y + wa.h <= 43);
        /* Minimize with its title key: the other comes to the front. */
        click(wa.x + wa.w - 8, wa.y);
        frame(160, 45);
        LS_CHECK(info(a, &wa));
        LS_EQ_INT(LS_DESK_WIN_MIN, wa.state);
        LS_EQ_INT(b, ls_desk_front());
        /* Its taskbar button brings it back. */
        click(13, 44);
        frame(160, 45);
        LS_EQ_INT(a, ls_desk_front());
        /* Maximize with a double click on the title: the whole work area. */
        LS_CHECK(info(a, &wa));
        ls_input_ev_t e = {.kind = LS_IEV_PTR_DOWN, .source = LS_ISRC_LOCAL, .button = LS_IBTN_LEFT,
                           .buttons = 1, .clicks = 2, .col = (int16_t)(wa.x + 20), .row = (int16_t)wa.y};
        ls_desk_input(&e);
        e.kind = LS_IEV_PTR_UP; e.buttons = 0; ls_desk_input(&e);
        frame(160, 45);
        LS_CHECK(info(a, &wa));
        LS_EQ_INT(LS_DESK_WIN_MAX, wa.state);
        LS_EQ_INT(0, wa.x); LS_EQ_INT(0, wa.y); LS_EQ_INT(160, wa.w); LS_EQ_INT(43, wa.h);
        /* Close with its cross, then the other through the window menu. */
        click(wa.x + wa.w - 2, wa.y);
        frame(160, 45);
        LS_EQ_INT(1, ls_desk_window_count());
        LS_EQ_INT(b, ls_desk_front());
        ls_desk_close(b);
        frame(160, 45);
        LS_EQ_INT(0, ls_desk_window_count());
        LS_EQ_INT(0, ls_desk_alloc_blocks());
        LS_EQ_INT(-1, ls_desk_front());
    }
}

LS_CASE(start_cascades_and_the_right_button_opens_the_right_menu)
{
    setup();
    click(3, 44);
    LS_EQ_INT(1, ls_desk_menu_depth());
    LABEL_IS(0, -1, "Programs");
    key(LS_TK_RIGHT);
    LS_EQ_INT(2, ls_desk_menu_depth());
    LABEL_IS(1, -1, "Radio");
    key(LS_TK_RIGHT);
    LS_EQ_INT(3, ls_desk_menu_depth());
    LABEL_IS(2, -1, "P25");
    /* Enter on it opens P25 in a window and closes every menu. */
    key(LS_TK_ENTER);
    frame(160, 45);
    LS_EQ_INT(0, ls_desk_menu_depth());
    LS_EQ_INT(1, ls_desk_window_count());
    /* The desktop's own menu, and a window's from its title. */
    ptr(LS_IEV_PTR_DOWN, LS_IBTN_RIGHT, 150, 30);
    LS_EQ_INT(1, ls_desk_menu_depth());
    LABEL_IS(0, 0, "Arrange icons");
    click(100, 20);                     /* outside: closes, and does nothing else */
    LS_EQ_INT(0, ls_desk_menu_depth());
    ls_desk_win_info_t w;
    LS_CHECK(ls_desk_window_at(0, &w));
    ptr(LS_IEV_PTR_DOWN, LS_IBTN_RIGHT, w.x + 20, w.y);
    LABEL_IS(0, 0, "Restore");
    /* Hover moves the highlight, Esc closes one level at a time. */
    ls_input_ev_t h = {.kind = LS_IEV_PTR_MOVE, .source = LS_ISRC_LOCAL, .col = (int16_t)(w.x + 24), .row = (int16_t)(w.y + 4)};
    ls_desk_input(&h);
    LABEL_IS(0, -1, "Minimize");
    key(LS_TK_ESC);
    LS_EQ_INT(0, ls_desk_menu_depth());
    ls_desk_close_all();
    frame(160, 45);
}

LS_CASE(a_smaller_grid_keeps_every_title_on_screen)
{
    setup();
    const int id = ls_desk_open_app("p25");
    ls_desk_move(id, 40, 10);
    frame(214, 60);
    frame(120, 40);
    ls_desk_win_info_t w;
    LS_CHECK(info(id, &w));
    LS_CHECK(w.w <= 120 && w.x + 8 <= 120 && w.y < 38);
    LS_CHECK(!w.has_snapshot);
    frame(214, 60);
    ls_desk_close_all();
    frame(160, 45);
    LS_EQ_INT(0, ls_desk_alloc_blocks());
    ls_desk_set_enabled(false);
}

LS_CASE(dense_desktop_maximizes_and_hits_beyond_column_255)
{
    setup();
    const int sizes[][2] = {{360, 105}, {384, 112}};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const int cols = sizes[i][0], rows = sizes[i][1];
        frame(cols, rows);
        const int id = ls_desk_open_app("p25");
        ls_desk_maximize(id);
        frame(cols, rows);
        ls_desk_win_info_t w;
        LS_CHECK(info(id, &w));
        LS_EQ_INT(LS_DESK_WIN_MAX, w.state);
        LS_EQ_INT(cols, w.w); LS_EQ_INT(rows - 2, w.h);
        LS_EQ_INT(w.cw, s_win_area.w); LS_EQ_INT(w.ch, s_win_area.h);
        int bx, by, bw, bh;
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 2, &bx, &by, &bw, &bh));
        s_win_hit = -2;
        const int x = w.cx + bx + bw / 2;
        click(x, w.cy + by + bh / 2);
        LS_EQ_INT(2, s_win_hit);
        LS_CHECK(w.x + w.w - 2 > 255);
        click(w.x + w.w - 2, w.y); /* the cross near column 384 */
        frame(cols, rows);
        LS_EQ_INT(0, ls_desk_window_count());
        LS_EQ_INT(0, ls_desk_alloc_blocks());
    }
    frame(160, 45);
    ls_desk_set_enabled(false);
}


LS_CASE(app_finger_is_never_polled_back_as_desktop_input)
{
    setup();int id=ls_desk_open_app("p25");frame(160,45);
    dk_win_t *w=dk_win(id);tui_rect c;dk_win_rects(w,NULL,&c);
    LS_CHECK(c.x>0 && c.y>0);
    ls_input_ev_t e={.kind=LS_IEV_PTR_DOWN,.source=LS_ISRC_LOCAL,.button=LS_IBTN_LEFT,
        .buttons=1,.col=c.x+25,.row=c.y+12,.px=(c.x+25)*10+3,.py=(c.y+12)*17+2};
    LS_CHECK(ls_desk_input(&e));
    e.kind=LS_IEV_PTR_MOVE;e.col-=20;e.row-=6;e.px-=200;e.py-=102;
    LS_CHECK(ls_desk_input(&e));
    for(int i=0;i<8;i++) {
        frame(160,45);
        int sc,sr,col,row,x,y;
        LS_CHECK(ls_tui_touch_held(&sc,&sr,&col,&row));
        LS_EQ_INT(25,sc);LS_EQ_INT(12,sr);LS_EQ_INT(5,col);LS_EQ_INT(6,row);
        LS_CHECK(ls_tui_touch_px(&x,&y,NULL,NULL,NULL));
        LS_EQ_INT(53,x);LS_EQ_INT(104,y);
        LS_CHECK(!ls_tui_touch_input_held(NULL,NULL,NULL,NULL));
    }
    e.kind=LS_IEV_PTR_UP;e.buttons=0;LS_CHECK(ls_desk_input(&e));
    LS_CHECK(!ls_tui_touch_held(NULL,NULL,NULL,NULL));
}
LS_CASE(wheel_preserves_direction_steps_and_window_relative_pointer)
{
    setup();int id=ls_desk_open_app("p25");frame(160,45);
    dk_win_t *w=dk_win(id);tui_rect c;dk_win_rects(w,NULL,&c);
    ls_input_ev_t e={.kind=LS_IEV_WHEEL,.col=c.x+10,.row=c.y+7,.wheel=-2};
    int before=s_keys;LS_CHECK(ls_desk_input(&e));
    LS_EQ_INT(before+2,s_keys);LS_EQ_INT(LS_TK_WHEEL_UP,s_last_key);
    LS_EQ_INT(10,s_wheel_col);LS_EQ_INT(7,s_wheel_row);
    LS_CHECK(!ls_tui_pointer_cell(NULL,NULL));
    e.wheel=1;LS_CHECK(ls_desk_input(&e));LS_EQ_INT(LS_TK_WHEEL_DOWN,s_last_key);
    ls_desk_fullscreen(true);e.col=34;e.row=18;e.wheel=-1;
    LS_CHECK(ls_desk_input(&e));LS_EQ_INT(LS_TK_WHEEL_UP,s_last_key);
    LS_EQ_INT(34,s_wheel_col);LS_EQ_INT(18,s_wheel_row);
}

LS_CASE(raw_terminal_finger_is_translated_once_and_retains_grid_pixels)
{
    setup();int id=ls_desk_open_app("p25");frame(160,45);
    dk_win_t *w=dk_win(id);tui_rect c;dk_win_rects(w,NULL,&c);
    int x=(c.x+25)*10+3,y=(c.y+12)*17+2;
    ls_tui_touch_remote(c.x+25,c.y+12,x,y,true);frame(160,45);
    ls_tui_touch_remote(c.x+5,c.y+6,x-200,y-102,true);
    for(int i=0;i<8;i++) {
        frame(160,45);int sc,sr,col,row,px,py;
        LS_CHECK(ls_tui_touch_held(&sc,&sr,&col,&row));
        LS_EQ_INT(25,sc);LS_EQ_INT(12,sr);LS_EQ_INT(5,col);LS_EQ_INT(6,row);
        LS_CHECK(ls_tui_touch_px(&px,&py,NULL,NULL,NULL));
        LS_EQ_INT(53,px);LS_EQ_INT(104,py);
        LS_CHECK(ls_tui_touch_input_held(&sc,&sr,&col,&row));
        LS_EQ_INT(c.x+25,sc);LS_EQ_INT(c.y+12,sr);
        LS_EQ_INT(c.x+5,col);LS_EQ_INT(c.y+6,row);
    }
    /* Pixels can change without crossing a cell edge. */
    ls_tui_touch_remote(c.x+5,c.y+6,x-199,y-101,true);frame(160,45);
    int px,py;LS_CHECK(ls_tui_touch_px(&px,&py,NULL,NULL,NULL));
    LS_EQ_INT(54,px);LS_EQ_INT(105,py);
    ls_tui_touch_remote(c.x+5,c.y+6,x-199,y-101,false);frame(160,45);
    LS_CHECK(!ls_tui_touch_held(NULL,NULL,NULL,NULL));
}

/* Include the wire codec and UI queue, not just a direct compat tap. */
static void wire_pointer(ls_input_ev_t e)
{
    uint8_t bytes[LS_INPUT_WIRE_SIZE];
    char hex[LS_INPUT_WIRE_SIZE * 2 + 1];
    ls_input_encode(&e, bytes);
    for (unsigned i = 0; i < sizeof bytes; i++) sprintf(hex + i * 2, "%02x", bytes[i]);
    LS_CHECK(ls_input_decode_hex(hex));
    LS_EQ_INT(1, ls_input_drain());
}

static void lap_finger(bool down, int x, int y, int x0, int y0)
{
    lap_touch_t t = {0};
    LS_CHECK(lap_touch(&t));
    LS_EQ_INT(down, t.down);
    LS_EQ_INT(x, t.x); LS_EQ_INT(y, t.y);
    LS_EQ_INT(x0, t.x0); LS_EQ_INT(y0, t.y0);
}

LS_CASE(desktop_wire_keeps_lap_finger_held_in_windowed_and_focused_modes)
{
    for (int focused = 0; focused < 2; focused++) {
        setup();
        const int id = ls_desk_open_app("p25");
        frame(160, 45);
        if (focused) { ls_desk_focus(true); frame(160, 45); }
        ls_desk_win_info_t w;
        LS_CHECK(info(id, &w));
        const int ox = focused ? 0 : w.cx, oy = focused ? 0 : w.cy;
        const int taps = s_touches;
        ls_input_ev_t e = {.kind = LS_IEV_PTR_DOWN, .button = LS_IBTN_LEFT, .buttons = 1,
            .col = ox + 25, .row = oy + 12, .px = (ox + 25) * 10 + 3, .py = (oy + 12) * 17 + 2};
        wire_pointer(e); frame(160, 45);
        lap_finger(true, 253, 206, 253, 206);
        /* Pixel movement within the same cell, followed by larger drags. */
        e.kind = LS_IEV_PTR_MOVE; e.px++; e.py++;
        wire_pointer(e); frame(160, 45);
        lap_finger(true, 254, 207, 253, 206);
        e.col -= 20; e.row -= 6; e.px -= 200; e.py -= 102;
        wire_pointer(e); frame(160, 45);
        lap_finger(true, 54, 105, 253, 206);
        e.col += 3; e.row += 2; e.px += 30; e.py += 34;
        wire_pointer(e); frame(160, 45);
        for (int i = 0; i < 5; i++) { frame(160, 45); lap_finger(true, 84, 139, 253, 206); }
        /* Releasing another button must leave the left finger down. */
        e.kind = LS_IEV_PTR_UP; e.button = LS_IBTN_RIGHT;
        wire_pointer(e); frame(160, 45); lap_finger(true, 84, 139, 253, 206);
        e.button = LS_IBTN_LEFT; e.buttons = 0;
        wire_pointer(e); frame(160, 45); lap_finger(false, 84, 139, 253, 206);
        LS_EQ_INT(taps, s_touches); /* a drag must not turn into a click */
        e.kind = LS_IEV_PTR_DOWN; e.buttons = 1;
        wire_pointer(e); frame(160, 45); lap_finger(true, 84, 139, 84, 139);
        e.kind = LS_IEV_RELEASE_ALL;
        wire_pointer(e); frame(160, 45);
        lap_touch_t t; LS_CHECK(lap_touch(&t)); LS_CHECK(!t.down);
        e.kind = LS_IEV_PTR_MOVE;
        wire_pointer(e); frame(160, 45); LS_CHECK(lap_touch(&t)); LS_CHECK(!t.down);
        ls_desk_win_info_t after; LS_CHECK(info(id, &after));
        LS_EQ_INT(w.x, after.x); LS_EQ_INT(w.y, after.y);
        /* An ordinary click still reaches the app's button exactly once. */
        int bx, by, bw, bh;
        LS_CHECK(ls_btn_rect_slot(LS_BTN_SLOT_SCREEN, 1, &bx, &by, &bw, &bh));
        e.kind = LS_IEV_PTR_DOWN; e.col = ox + bx + bw / 2; e.row = oy + by + bh / 2;
        e.px = e.col * 10 + 3; e.py = e.row * 17 + 2; e.buttons = 1;
        wire_pointer(e); frame(160, 45);
        e.kind = LS_IEV_PTR_UP; e.buttons = 0;
        wire_pointer(e); frame(160, 45);
        LS_EQ_INT(taps + 1, s_touches); LS_EQ_INT(1, s_win_hit);
        /* Changing modes cancels the old capture; moves cannot revive it. */
        e.kind = LS_IEV_PTR_DOWN; e.buttons = 1;
        wire_pointer(e); frame(160, 45);
        ls_desk_focus(!focused); frame(160, 45);
        LS_CHECK(lap_touch(&t)); LS_CHECK(!t.down);
        e.kind = LS_IEV_PTR_MOVE;
        wire_pointer(e); frame(160, 45); LS_CHECK(lap_touch(&t)); LS_CHECK(!t.down);
    }
}

LS_CASE(press_that_raises_a_window_also_starts_its_lap_finger)
{
    setup();
    const int id = ls_desk_open_app("p25"); frame(160, 45);
    ls_desk_win_info_t w; LS_CHECK(info(id, &w));
    ls_desk_open_app("fm"); frame(160, 45);
    const int taps = s_touches;
    /* The exposed left edge of P25, outside FM's cascaded window. */
    ls_input_ev_t e = {.kind = LS_IEV_PTR_DOWN, .button = LS_IBTN_LEFT, .buttons = 1,
        .col = w.cx + 1, .row = w.cy + 12, .px = (w.cx + 1) * 10 + 3, .py = (w.cy + 12) * 17 + 2};
    wire_pointer(e); frame(160, 45);
    LS_EQ_INT(id, ls_desk_front()); lap_finger(true, 13, 206, 13, 206);
    e.kind = LS_IEV_PTR_MOVE; e.col += 10; e.px += 100;
    wire_pointer(e); frame(160, 45); lap_finger(true, 113, 206, 13, 206);
    e.kind = LS_IEV_PTR_UP; e.buttons = 0;
    wire_pointer(e); frame(160, 45); lap_finger(false, 113, 206, 13, 206);
    LS_EQ_INT(taps, s_touches);
}

LS_CASE(losing_window_focus_or_opening_a_menu_cancels_a_held_finger)
{
    for (int action = 0; action < 4; action++) {
        setup();
        const int id = ls_desk_open_app("p25"); frame(160, 45);
        ls_desk_open_app("fm"); frame(160, 45);
        ls_desk_raise(id); frame(160, 45);
        ls_desk_win_info_t w; LS_CHECK(info(id, &w));
        ls_input_ev_t e = {.kind = LS_IEV_PTR_DOWN, .button = LS_IBTN_LEFT, .buttons = 1,
            .col = w.cx + 25, .row = w.cy + 12, .px = (w.cx + 25) * 10 + 3, .py = (w.cy + 12) * 17 + 2};
        wire_pointer(e); frame(160, 45); lap_finger(true, 253, 206, 253, 206);
        if (action == 0) key(LS_TK_F6);
        else if (action == 1) ls_desk_minimize(id);
        else if (action == 2) ls_desk_close(id);
        else key(LS_TK_F10);
        frame(160, 45);
        LS_CHECK(!ls_tui_touch_held(NULL, NULL, NULL, NULL));
        LS_CHECK(!ls_lap_sys_host()->down);
        e.kind = LS_IEV_PTR_MOVE;
        wire_pointer(e); frame(160, 45);
        LS_CHECK(!ls_tui_touch_held(NULL, NULL, NULL, NULL));
    }
}

/* The desk test supplies its own LAP execution context; no loaded app here. */
void ls_lap_input_enable(bool on) { (void)on; }
void ls_lap_input_touch(int x, int y, bool down) { (void)x; (void)y; (void)down; }
bool ls_lap_api_flush_acquire(void) { return false; }
void ls_lap_api_flush_release(void) {}
bool ls_lap_api_files_flush(void) { return false; }
uint32_t ls_lap_granted(void) { return 0; }

static ls_input_ev_t native_last;
static int native_x, native_y, native_events, native_lost, native_resumed;
void ls_lap_input_event(const ls_input_ev_t *ev, int x, int y) {
    native_last = *ev; native_x = x; native_y = y; native_events++;
}
void ls_lap_lifecycle(unsigned kind, int w, int h) {
    (void)w; (void)h;
    if (kind == LAP_INPUT_FOCUS_LOST) native_lost++;
    if (kind == LAP_INPUT_RESUME) native_resumed++;
}
static void type(const char *s)
{
    for (; *s; s++) {
        ls_input_ev_t e = {.kind = LS_IEV_KEY_DOWN, .source = LS_ISRC_LOCAL, .clicks = 1, .key = LS_TK_CHAR, .ch = *s};
        LS_CHECK(ls_desk_input(&e));
    }
}
static int item_named(const char *label)
{
    for (int i = 0; i < dk_items_count(); i++) if (!strcmp(dk_items_label(dk_items_at(i)), label)) return i;
    return -1;
}

LS_CASE(shortcuts_are_made_renamed_binned_and_kept_from_the_gui)
{
    s_store_keep = false;
    setup();
    const int stock = dk_items_count();
    LS_CHECK(stock >= 4);                              /* p25, fm, Control Panel, Recycle Bin */
    LS_CHECK(item_named("RECYCLE BIN") >= 0);
    /* The desktop's menu: New, a shortcut to an app, picked from the list. */
    ptr(LS_IEV_PTR_DOWN, LS_IBTN_RIGHT, 100, 30);
    LABEL_IS(0, 1, "New");
    dk_menu_close_all();
    dk_do(A_NEW_APP, 0);
    frame(160, 45);
    LS_CHECK(dk_win_shell(DK_SHELL_PICK) != NULL);
    key(LS_TK_ENTER);                                   /* the first app in the list */
    frame(160, 45);
    LS_CHECK(dk_win_shell(DK_SHELL_PICK) == NULL);
    LS_EQ_INT(stock + 1, dk_items_count());
    const int made = dk_items_count() - 1;
    LS_EQ_INT(DKI_APP, dk_items_at(made)->kind);
    /* Rename it through the dialog: the old name is there to edit. */
    dk_do(A_ITEM_RENAME, made);
    frame(160, 45);
    LS_CHECK(dk_win_shell(DK_SHELL_PROMPT) != NULL);
    for (int i = 0; i < 16; i++) key(LS_TK_BACKSPACE);
    type("SCANNER");
    key(LS_TK_ENTER);
    frame(160, 45);
    LS_CHECK(dk_win_shell(DK_SHELL_PROMPT) == NULL);
    LS_EQ_INT(made, item_named("SCANNER"));
    /* Dragged somewhere, then the desk goes off and on: it is where it was left. */
    const tui_rect r0 = dk_items_rect(made);
    ptr(LS_IEV_PTR_DOWN, LS_IBTN_LEFT, r0.x + 2, r0.y + 2);
    ls_input_ev_t mv = {.kind = LS_IEV_PTR_MOVE, .source = LS_ISRC_LOCAL, .buttons = 1, .col = 90, .row = 20};
    ls_desk_input(&mv);
    ptr(LS_IEV_PTR_UP, LS_IBTN_LEFT, 90, 20);
    const tui_rect r1 = dk_items_rect(made);
    LS_EQ_INT(88, r1.x); LS_EQ_INT(18, r1.y);
    s_store_keep = true;
    ls_desk_set_enabled(false);
    ls_desk_set_enabled(true);
    frame(160, 45);
    LS_EQ_INT(stock + 1, dk_items_count());
    const int again = item_named("SCANNER");
    LS_CHECK(again >= 0);
    LS_EQ_INT(88, dk_items_rect(again).x); LS_EQ_INT(18, dk_items_rect(again).y);
    /* Delete sends it to the bin; the bin gives it back; the bin itself stays. */
    dk_do(A_ITEM_DELETE, again);
    LS_EQ_INT(stock, dk_items_count());
    LS_EQ_INT(1, dk_items_binned(NULL, 0));
    dk_icon_t *gone[4];
    LS_EQ_INT(1, dk_items_binned(gone, 4));
    dk_items_restore(gone[0]);
    LS_EQ_INT(stock + 1, dk_items_count());
    const int bin = item_named("RECYCLE BIN");
    LS_CHECK(!dk_items_delete(bin));
    LS_CHECK(item_named("RECYCLE BIN") >= 0);
    frame(160, 45);
    ls_desk_close_all();
    s_store_keep = false;
    s_store_n = 0;
}

LS_CASE(an_icon_placed_on_a_default_slot_never_hides_the_icon_that_owned_it)
{
    s_store_keep = false;
    setup();
    frame(160, 45);
    const int n = dk_items_count();
    LS_CHECK(n >= 3);
    /* A saved spot lands on icon 0's default slot (an old placement after the icon set grew). */
    const tui_rect slot0 = dk_items_rect(0);
    dk_items_place(n - 1, slot0.x, slot0.y);
    const tui_rect moved = dk_items_rect(n - 1);
    LS_EQ_INT(slot0.x, moved.x); LS_EQ_INT(slot0.y, moved.y);
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            const tui_rect a = dk_items_rect(i), b = dk_items_rect(j);
            LS_CHECK(!(a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h));
        }
    ls_desk_close_all();
    s_store_n = 0;
}

LS_CASE(a_window_opens_where_it_was_left_and_the_ninth_says_why)
{
    s_store_keep = false;
    setup();
    const int id = ls_desk_open_app("p25"); frame(160, 45);
    ls_desk_move(id, 30, 5);
    ls_desk_resize(id, 100, 30);                      /* no free size: the smallest preset that big, Medium */
    ls_desk_set_size(id, LS_DESK_SIZE_LARGE);
    ls_desk_close(id);
    const int back = ls_desk_open_app("p25"); frame(160, 45);
    ls_desk_win_info_t w; LS_CHECK(info(back, &w));
    LS_EQ_INT(30, w.x); LS_EQ_INT(1, w.y); LS_EQ_INT(122, w.w); LS_EQ_INT(42, w.h);   /* Large, kept on the work area */
    LS_EQ_INT(LS_DESK_SIZE_LARGE, ls_desk_size(back));
    ls_desk_set_size(back, LS_DESK_SIZE_SMALL);
    ls_desk_move(back, 30, 5);
    LS_CHECK(info(back, &w)); LS_EQ_INT(82, w.w); LS_EQ_INT(28, w.h);
    /* Move by the keys from the window menu: arrows step, Esc puts it back. */
    dk_do(A_WIN_MOVE, back);
    key(LS_TK_RIGHT); key(LS_TK_DOWN);
    LS_CHECK(info(back, &w)); LS_EQ_INT(32, w.x); LS_EQ_INT(6, w.y);
    key(LS_TK_ESC);
    LS_CHECK(info(back, &w)); LS_EQ_INT(30, w.x); LS_EQ_INT(5, w.y);
    /* The switcher: Ctrl+Tab steps, letting Ctrl go brings that window up. */
    const int fm = ls_desk_open_app("fm"); frame(160, 45);
    LS_EQ_INT(fm, ls_desk_front());
    ls_input_ev_t tab = {.kind = LS_IEV_KEY_DOWN, .source = LS_ISRC_LOCAL, .clicks = 1, .key = LS_TK_TAB, .mods = LS_IMOD_CTRL};
    ls_desk_input(&tab);
    LS_EQ_INT(fm, ls_desk_front());                     /* not until the key is let go */
    ls_input_ev_t up = {.kind = LS_IEV_KEY_UP, .source = LS_ISRC_LOCAL, .key = LS_TK_CTRL};
    ls_desk_input(&up);
    LS_EQ_INT(back, ls_desk_front());
    /* Eight windows is the limit; the message that says so still opens. */
    ls_desk_close_all();
    ls_desk_open_about(); ls_desk_open_display(0); ls_desk_open_app("p25"); ls_desk_open_app("fm");
    LS_CHECK(ls_desk_shell_open("tasks", -1)); LS_CHECK(ls_desk_shell_open("bin", -1));
    LS_CHECK(ls_desk_shell_open("run", -1)); LS_CHECK(ls_desk_shell_open("control", -1));
    frame(160, 45);
    LS_EQ_INT(8, ls_desk_window_count());
    dk_do(A_NEW_APP, 0);                                /* a ninth ordinary window */
    frame(160, 45);
    LS_CHECK(dk_win_shell(DK_SHELL_PICK) == NULL);
    LS_CHECK(dk_win_shell(DK_SHELL_MSG) != NULL);
    LS_EQ_INT(9, ls_desk_window_count());
    key(LS_TK_ENTER);                                   /* OK */
    LS_EQ_INT(8, ls_desk_window_count());
    ls_desk_close_all();
    frame(160, 45);
}

LS_CASE(native_pointer_buttons_keep_capture_and_client_pixels)
{
    setup();
    const int id = ls_desk_open_app("p25"); frame(160, 45);
    dk_win_t *win = dk_win(id); LS_CHECK(win && win->app);
    const ls_app_t *original = win->app;
    ls_tui_screen_t native_screen = *original->screen; native_screen.name = "APP";
    ls_app_t native_app = *original; native_app.screen = &native_screen; win->app = &native_app;
    ls_desk_win_info_t w; LS_CHECK(info(id, &w));
    ls_input_ev_t e = {.kind = LS_IEV_PTR_DOWN, .button = LS_IBTN_RIGHT, .buttons = 4,
        .col = w.cx + 5, .row = w.cy + 5, .px = (w.cx + 5) * 10 + 3, .py = (w.cy + 5) * 17 + 2};
    native_events = 0; wire_pointer(e);
    LS_EQ_INT(1, native_events); LS_EQ_INT(4, native_last.buttons);
    LS_EQ_INT(53, native_last.px - native_x); LS_EQ_INT(87, native_last.py - native_y);
    LS_EQ_INT(0, dk_menu_depth());
    e.kind = LS_IEV_PTR_MOVE; e.col = w.cx - 2; e.px = e.col * 10;
    wire_pointer(e); LS_EQ_INT(2, native_events); LS_EQ_INT(4, native_last.buttons);
    e.kind = LS_IEV_PTR_UP; e.buttons = 0; wire_pointer(e);
    LS_EQ_INT(3, native_events); LS_EQ_INT(0, native_last.buttons);
    native_lost = native_resumed = 0;
    ls_desk_minimize(id); LS_EQ_INT(1, native_lost);
    ls_desk_raise(id); LS_EQ_INT(1, native_resumed);
    win->app = original;
}

/* Every text role has 4.5 to 1 on its own ground in every scheme's own
   palette, greyed text is apart from live text, and the light schemes keep
   their colours: good, warn, bad, info and mesh are five hues, none black. */
LS_CASE(roles_read_in_every_scheme)
{
    setup();
    static const int TEXT[] = {R_DESK_TEXT, R_FACE, R_STRONG, R_TITLE_ON, R_TITLE_OFF, R_SELECT, R_SELECT_DIM, R_KEY,
                               R_KEY_DOWN, R_ACCEL, R_TIP, R_GOOD, R_WARN, R_BAD, R_INFO, R_MESH, R_STRIPE, R_TASKKEY,
                               R_TASKHOVER, R_TRAY, R_MENU};
    for (int s = 0; s < dk_scheme_count(); s++) {
        ls_desk_set_theme(s);
        frame(160, 45);
        for (unsigned i = 0; i < sizeof(TEXT) / sizeof(TEXT[0]); i++) {
            const uint8_t a = dk_attr(TEXT[i]);
            if (dk_contrast(TUI_ATTR_FG(a), TUI_ATTR_BG(a)) < 45)
                printf("scheme %d (%s) role %d: %d\n", s, dk_scheme_name(s), TEXT[i], dk_contrast(TUI_ATTR_FG(a), TUI_ATTR_BG(a)));
            LS_CHECK(dk_contrast(TUI_ATTR_FG(a), TUI_ATTR_BG(a)) >= 45);
        }
        const uint8_t face = dk_attr(R_FACE), dis = dk_attr(R_DISABLED);
        LS_CHECK(dk_contrast(TUI_ATTR_FG(dis), TUI_ATTR_BG(dis)) >= 18);
        if (dk_light_face() || s == LS_DESK_THEME_BAY95) {
            LS_CHECK(TUI_ATTR_FG(dis) != TUI_ATTR_FG(face));
            LS_CHECK(TUI_ATTR_FG(dis) != TUI_ATTR_FG(dk_attr(R_STRONG)));
        }
        if (dk_light_face()) {
            static const int HUES[] = {R_GOOD, R_WARN, R_BAD, R_INFO, R_MESH};
            for (int i = 0; i < 5; i++) {
                const uint8_t fi = TUI_ATTR_FG(dk_attr(HUES[i])) & 7;
                LS_CHECK(fi != TUI_BLACK && fi != TUI_WHITE);
                for (int j = 0; j < i; j++) LS_CHECK(fi != (TUI_ATTR_FG(dk_attr(HUES[j])) & 7));
            }
            LS_CHECK(dk_contrast(TUI_ATTR_FG(dk_hue(TUI_CYAN)), dk_face_bg()) >= 45);
        }
    }
    ls_desk_set_theme(0);
    frame(160, 45);
}

/* What the grid shows, as text: a row holds s. */
static bool grid_has(const char *s)
{
    char line[400];
    for (int y = 0; y < g_sf.h; y++) {
        int n = 0;
        for (int x = 0; x < g_sf.w && n < (int)sizeof(line) - 1; x++) {
            const int ch = g_sf.back[(size_t)y * g_sf.w + x].ch;
            line[n++] = ch >= 32 && ch < 127 ? (char)ch : ' ';
        }
        line[n] = 0;
        if (strstr(line, s)) return true;
    }
    return false;
}
static void key_mod(ls_tk_t k, char ch, uint8_t mods)
{
    ls_input_ev_t e = {.kind = LS_IEV_KEY_DOWN, .source = LS_ISRC_LOCAL, .clicks = 1, .key = (uint16_t)k, .ch = ch, .mods = mods};
    LS_CHECK(ls_desk_input(&e));
}

/* Shift+Tab walks the focus backwards (from the first control to the tab
   strip, where Right changes the tab; a plain Tab goes on to the next
   control, where it does not), and Alt with a tab's marked letter brings
   that tab up. */
LS_CASE(sheet_shift_tab_and_alt_letter)
{
    setup();
    ls_desk_open_display(0); frame(160, 45);
    LS_CHECK(grid_has("Wallpaper") || grid_has("Picture"));
    LS_CHECK(!grid_has("Scheme:"));
    key_mod(LS_TK_TAB, 0, 0); key(LS_TK_RIGHT); frame(160, 45);
    LS_CHECK(!grid_has("Scheme:"));                     /* Tab forward: still on Background */
    ls_desk_close(ls_desk_front());
    ls_desk_open_display(0); frame(160, 45);
    key_mod(LS_TK_TAB, 0, LS_IMOD_SHIFT); key(LS_TK_RIGHT); frame(160, 45);
    LS_CHECK(grid_has("Scheme:"));                      /* Shift+Tab: the tab strip, Right: Appearance */
    key_mod(LS_TK_CHAR, 'n', LS_IMOD_ALT); frame(160, 45);
    LS_CHECK(grid_has("Brightness:"));                  /* Alt+N: Settings */
    key_mod(LS_TK_CHAR, 'e', LS_IMOD_ALT); frame(160, 45);
    LS_CHECK(grid_has("Animations") || !grid_has("Brightness:"));
    ls_desk_close_all(); frame(160, 45);
}

/* A slider that is heard or seen as it moves goes back when its sheet is
   closed by the title key, as it does on Cancel. */
LS_CASE(sheet_closed_by_its_title_key_is_cancel)
{
    extern int display_ctl_get_user(void);
    setup();
    const int was = display_ctl_get_user();
    ls_desk_open_display(3); frame(160, 45); frame(160, 45);   /* the sheet sizes its window in its first frame */
    LS_CHECK(grid_has("Brightness:"));
    key(LS_TK_RIGHT); frame(160, 45);
    LS_CHECK(display_ctl_get_user() != was);            /* live: the panel light moved */
    ls_desk_close(ls_desk_front()); frame(160, 45);     /* the title bar's X */
    LS_EQ_INT(was, display_ctl_get_user());
    ls_desk_open_display(3); frame(160, 45);
    key(LS_TK_RIGHT); frame(160, 45);
    key(LS_TK_ENTER); frame(160, 45);                   /* OK keeps it */
    LS_CHECK(display_ctl_get_user() != was);
    ls_desk_open_display(3); frame(160, 45);
    key(LS_TK_LEFT); key(LS_TK_ENTER); frame(160, 45);
    LS_EQ_INT(was, display_ctl_get_user());
}

/* F10 is the menu bar of the window in front; with no window, Start. */
LS_CASE(f10_is_the_front_windows_menu_bar)
{
    setup();
    key(LS_TK_F10); frame(160, 45);
    LS_EQ_INT(1, dk_menu_depth()); LS_EQ_INT(M_START, dk_menu_at(0)->id);
    key(LS_TK_F10); frame(160, 45);
    LS_EQ_INT(0, dk_menu_depth());
    const int id = ls_desk_open_app("fm"); frame(160, 45); frame(160, 45);
    LS_CHECK(id >= 0);
    key(LS_TK_F10); frame(160, 45);
    LS_EQ_INT(1, dk_menu_depth());
    LS_CHECK(dk_menu_at(0)->id >= M_BAR_FILE && dk_menu_at(0)->id <= M_BAR_HELP);
    LS_EQ_INT(id, dk_menu_at(0)->arg);
    key(LS_TK_RIGHT); frame(160, 45);
    LS_EQ_INT(1, dk_menu_depth());
    key(LS_TK_F10); frame(160, 45);
    LS_EQ_INT(0, dk_menu_depth());
    ls_desk_close_all(); frame(160, 45);
}

/* Shut Down: Tab moves the ring from the choices to Yes and No, Shift+Tab
   back; Enter on No closes it and nothing else happens. */
LS_CASE(shut_down_buttons_take_tab_and_enter)
{
    setup();
    ls_desk_open_app("fm"); frame(160, 45);
    ls_desk_open_shutdown(); frame(160, 45);
    LS_EQ_INT(2, ls_desk_window_count());
    key(LS_TK_DOWN);                                    /* Close all windows */
    key_mod(LS_TK_TAB, 0, 0); key_mod(LS_TK_TAB, 0, 0); /* Yes, then No */
    key(LS_TK_ENTER); frame(160, 45);
    LS_EQ_INT(1, ls_desk_window_count());               /* No: the app window is still there */
    ls_desk_open_shutdown(); frame(160, 45);
    key(LS_TK_DOWN);
    key_mod(LS_TK_TAB, 0, 0); key_mod(LS_TK_TAB, 0, 0); key_mod(LS_TK_TAB, 0, LS_IMOD_SHIFT);   /* back on Yes */
    key(LS_TK_ENTER); frame(160, 45);
    LS_EQ_INT(0, ls_desk_window_count());
}

/* Several icons at once: Ctrl+click adds one, a rubber band over the ground
   takes what it touches, and the group is dragged as one. */
void ls_shim_time_advance(int64_t us);
static void ptr_mod(int kind, int col, int row, uint8_t mods)
{
    ls_input_ev_t e = {.kind = (uint8_t)kind, .source = LS_ISRC_LOCAL, .button = LS_IBTN_LEFT,
                       .buttons = kind == LS_IEV_PTR_UP ? 0 : 1, .clicks = 1, .col = (int16_t)col, .row = (int16_t)row, .mods = mods};
    LS_CHECK(ls_desk_input(&e));
}
static void drag_icon(int from_col, int from_row, int dx, int dy)
{
    ptr_mod(LS_IEV_PTR_DOWN, from_col, from_row, 0);
    for (int k = 1; k <= 4; k++) ptr_mod(LS_IEV_PTR_MOVE, from_col + dx * k / 4, from_row + dy * k / 4, 0);
    ptr_mod(LS_IEV_PTR_UP, from_col + dx, from_row + dy, 0);
    frame(160, 45);
}
LS_CASE(icons_select_together_and_move_as_a_group)
{
    setup();
    LS_CHECK(dk_items_count() >= 3);
    tui_rect r0 = dk_items_rect(0), r1 = dk_items_rect(1), r2 = dk_items_rect(2);
    /* Ctrl+click: 0 and 1, then 0 is dragged and 1 comes with it; 2 stays */
    ptr_mod(LS_IEV_PTR_DOWN, r0.x + 3, r0.y + 2, 0); ptr_mod(LS_IEV_PTR_UP, r0.x + 3, r0.y + 2, 0);
    ls_shim_time_advance(1000000);                      /* not a double-click */
    ptr_mod(LS_IEV_PTR_DOWN, r1.x + 3, r1.y + 2, LS_IMOD_CTRL); ptr_mod(LS_IEV_PTR_UP, r1.x + 3, r1.y + 2, LS_IMOD_CTRL);
    ls_shim_time_advance(1000000);
    drag_icon(r0.x + 3, r0.y + 2, 60, 4);
    LS_EQ_INT(r0.x + 60, dk_items_rect(0).x); LS_EQ_INT(r0.y + 4, dk_items_rect(0).y);
    LS_EQ_INT(r1.x + 60, dk_items_rect(1).x); LS_EQ_INT(r1.y + 4, dk_items_rect(1).y);
    LS_EQ_INT(r2.x, dk_items_rect(2).x); LS_EQ_INT(r2.y, dk_items_rect(2).y);
    /* a plain click on the ground lets them go: now 0 moves alone */
    ls_shim_time_advance(1000000);
    LS_CHECK(dk_items_hit(30, 40) < 0);
    ptr_mod(LS_IEV_PTR_DOWN, 30, 40, 0); ptr_mod(LS_IEV_PTR_UP, 30, 40, 0);
    ls_shim_time_advance(1000000);
    r0 = dk_items_rect(0); r1 = dk_items_rect(1);
    drag_icon(r0.x + 3, r0.y + 2, 0, -2);
    LS_EQ_INT(r0.y - 2, dk_items_rect(0).y);
    LS_EQ_INT(r1.y, dk_items_rect(1).y);
    /* a rubber band from the ground across 0 and 1 takes both */
    ls_shim_time_advance(1000000);
    r0 = dk_items_rect(0); r1 = dk_items_rect(1);
    const int bx = r0.x + r0.w + 14, by = r0.y - 1;
    LS_CHECK(dk_items_hit(bx, by) < 0);
    ptr_mod(LS_IEV_PTR_DOWN, bx, by, 0);
    ptr_mod(LS_IEV_PTR_MOVE, r0.x + 5, r0.y + 2, 0);
    ptr_mod(LS_IEV_PTR_MOVE, r1.x + 5, r1.y + 2, 0);
    frame(160, 45);                                     /* the band is on the ground */
    ptr_mod(LS_IEV_PTR_UP, r1.x + 5, r1.y + 2, 0);
    ls_shim_time_advance(1000000);
    drag_icon(r1.x + 3, r1.y + 2, 10, 0);
    LS_EQ_INT(r0.x + 10, dk_items_rect(0).x);
    LS_EQ_INT(r1.x + 10, dk_items_rect(1).x);
    LS_EQ_INT(r2.x, dk_items_rect(2).x);
    dk_items_arrange(DK_ARR_RESET);
}

/* Windows have sizes, not free edges: an app's own minimum picks the first
   preset at least that big, the corner cell steps them, and the desktop's
   resolution is held for a viewer's 'term size'. */
LS_CASE(size_presets_app_minimum_and_desktop_resolution)
{
    setup();
    frame(160, 45);
    static ls_app_t big;
    big = APP_PLAIN;
    big.desk_cols = 90; big.desk_rows = 26;            /* more than Small's 80x24: Medium */
    const ls_app_t *was = ls_app_by_id("fm");
    LS_CHECK(was != NULL);
    int id = ls_desk_open_app("fm");
    dk_win(id)->app = &big;
    ls_desk_close(id);
    id = dk_open_app_win(&big);
    frame(160, 45);
    LS_EQ_INT(LS_DESK_SIZE_MEDIUM, ls_desk_size(id));
    big.desk_cols = 130;                                 /* wider than Large: maximized */
    ls_desk_close(id);
    id = dk_open_app_win(&big);
    frame(160, 45);
    LS_EQ_INT(LS_DESK_SIZE_MAX, ls_desk_size(id));
    ls_desk_close_all();
    /* No window is ever placed off the grid, not even before the first frame. */
    id = ls_desk_open_app("p25");
    ls_desk_move(id, -8, 0);
    ls_desk_win_info_t w;
    LS_CHECK(info(id, &w));
    LS_CHECK(w.x >= 0 && w.y >= 0 && w.x + w.w <= 160);
    /* The Size list under the title's size key. */
    dk_menu_open(M_WINSIZE, id, w.x, w.y + 1);
    LABEL_IS(0, 0, "Small"); LABEL_IS(0, 3, "Maximized");
    dk_menu_close_all();
    ls_desk_close_all();
    /* Resolution: held while the desk is on, never under 100x30, let go by 0x0. */
    int c = 0, r = 0;
    LS_CHECK(!ls_desk_res_set(80, 30));
    LS_CHECK(ls_desk_res_set(120, 45));
    LS_CHECK(ls_desk_res_get(&c, &r)); LS_EQ_INT(120, c); LS_EQ_INT(45, r);
    c = 200; r = 60;
    LS_CHECK(ls_desk_grid_hold(&c, &r)); LS_EQ_INT(120, c); LS_EQ_INT(45, r);
    LS_EQ_INT(2, dk_res_row());
    dk_res_pick(0);
    LS_CHECK(!ls_desk_res_get(&c, &r));
    LS_CHECK(!ls_desk_grid_hold(&c, &r));
    frame(160, 45);
}

/* Bluetooth switched off in RADIOS stays off under the desk. The tray and the
   keyboard window say so, and one key there switches it on and looks. */
static bool s_ble_boot = true, s_ble_search;
static int s_ble_starts, s_hid_scans;
bool settings_get_ble_at_boot(void) { return s_ble_boot; }
void settings_set_ble_at_boot(bool on) { s_ble_boot = on; }
void hid_keyboard_observe(bool on) { s_ble_search = on; }
uint32_t hid_scan_start(unsigned seconds) { (void)seconds; s_hid_scans++; return 1; }
static bool s_stale_key;
size_t hid_list_desktop_devices(hid_device_t *out, size_t n)
{
    if (!s_stale_key || !n) return 0;
    out[0] = (hid_device_t){.id = 1, .saved = true, .keyboard = true, .state = HID_DISCONNECTED};
    return 1;
}
bool ls_wireless_request(ls_wireless_op_t op, const char *a, const char *b)
{ (void)a; (void)b; s_ble_starts += op == LS_WIRELESS_BT_START; return true; }

static bool shown(const char *want)
{
    char line[161];
    for (int y = 0; y < g_sf.h; y++) {
        for (int x = 0; x < 160; x++) {
            const int cp = g_back[y * g_sf.w + x].ch;
            line[x] = cp >= 32 && cp < 127 ? (char)cp : '?';
        }
        line[160] = 0;
        if (strstr(line, want)) return true;
    }
    return false;
}

LS_CASE(bluetooth_off_is_kept_and_said_with_the_switch_beside_it)
{
    setup();
    ls_desk_close_all();
    s_ble_boot = true;
    frame(160, 45);
    LS_CHECK(s_ble_search);
    s_ble_boot = false;
    s_stale_key = true;
    frame(160, 45);
    LS_CHECK(!s_ble_search);
    /* LINK's own search is not taken away by the desk's next frame. */
    s_ble_search = true;
    frame(160, 45);
    LS_CHECK(s_ble_search);
    s_ble_search = false;
    s_hid_scans = s_ble_starts = 0;
    dk_keyboard_open(true);
    frame(160, 45);
    LS_CHECK(!s_ble_search);
    LS_EQ_INT(0, s_hid_scans);
    LS_CHECK(shown("Bluetooth is off: no keyboard connects"));
    LS_CHECK(shown("TURN BLUETOOTH ON [B]"));
    dk_win_t *w = dk_win_shell(DK_SHELL_KEYBOARD);
    LS_CHECK(w != NULL);
    if (!w) return;
    tui_rect c;
    dk_win_rects(w, NULL, &c);
    dk_keyboard_tap(c, c.x + c.w / 2, c.y + c.h - 3);
    frame(160, 45);
    LS_CHECK(s_ble_boot);
    LS_CHECK(s_ble_search);
    LS_EQ_INT(1, s_hid_scans);
    LS_EQ_INT(1, s_ble_starts);
    LS_CHECK(!shown("Bluetooth is off"));
    frame(160, 45);
    LS_EQ_INT(1, s_ble_starts);
    s_stale_key = false;
    ls_desk_close_all();
}
