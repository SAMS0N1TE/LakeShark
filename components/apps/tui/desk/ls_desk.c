extern _Bool ls_lap_mic_active(void) __attribute__((weak));
/* LakeShark Desktop: window manager, desktop, taskbar and tray, input.
   See ls_desk.h and lap3d_work/DESKTOP_UI_DESIGN.md sections 3 and 4.

   Motion rules: nothing here animates by timer. A window moves because the
   pointer moved, a lamp changes because the state did, the latency line
   changes because a sample came in. */

#include "ls_desk_priv.h"
#include "../../../lakeshark/core/ls_mem_plain.h"
#include "ls_desk_host.h"
#include "../ls_deskui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "../ls_tui_screen.h"
#include "../ls_tui_ui.h"
#include "../ls_tui_touch.h"
#include "../ls_icons.h"
#include "../ls_rterm.h"
extern bool ls_rterm_request_grid(int cols, int rows) __attribute__((weak));   /* a desk build without the feed */
#include "ls_gps.h"
#include "../../../lakeshark/core/ls_tz.h"
#include "../ls_braille.h"
#include "../ls_theme.h"

/* Things the tray reads that a small build may not link: weak, checked. */
extern void ls_rterm_status(ls_rterm_status_t *out) __attribute__((weak));
extern void ls_gps_get(ls_gps_state_t *out) __attribute__((weak));
extern int  ls_notify_unread(void) __attribute__((weak));
extern void ls_rterm_kick(void) __attribute__((weak));
extern void ls_rterm_web_kick(void) __attribute__((weak));
extern uint32_t hid_pairing_passkey(uint32_t *passkey) __attribute__((weak));
extern uint32_t hid_cancel(uint32_t operation) __attribute__((weak));

/* The desktop input side owns the latency meter; until it is linked, there
   is no figure and the tray shows none. */
__attribute__((weak)) bool ls_input_latency(int *p50_ms, int *p95_ms)
{
    (void)p50_ms; (void)p95_ms;
    return false;
}

#if defined(ESP_PLATFORM)
#include "ls_board.h"
#endif
#if defined(ESP_PLATFORM) && defined(LS_BOARD_DESK_NAME)
#define DK_BOARD LS_BOARD_DESK_NAME
#elif defined(ESP_PLATFORM) && defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME
#define DK_BOARD LS_BOARD_NAME
#elif defined(ESP_PLATFORM)
#define DK_BOARD "ESP32-P4"
#else
#define DK_BOARD "lssim"
#endif

enum { DRAG_NONE, DRAG_MOVE, DRAG_KEY, DRAG_CLIENT, DRAG_ICON, DRAG_BAND };
enum { KEY_MENU = 1, KEY_MIN, KEY_MAX, KEY_CLOSE, KEY_SIZE };
#define DESK_MIN_COLS 100
#define DESK_MIN_ROWS 30

EXT_RAM_BSS_ATTR static dk_win_t s_w[DK_WIN_SLOTS];
EXT_RAM_BSS_ATTR static ls_gps_state_t s_gps;
static int s_z[DK_WIN_SLOTS], s_nz;
static int s_next_id = 1;
static bool s_on, s_full, s_focus;
static bool s_touch_layout;
void ls_desk_set_touch_layout(bool enabled) { s_touch_layout = enabled; }
bool dk_touch_layout(void) { return s_touch_layout; }
static int title_height(void) { return s_touch_layout ? 2 : 1; }
static int title_key_width(void) { return s_touch_layout ? 4 : 3; }
static bool small_desk(int cols, int rows)
{
    return !s_touch_layout && (cols < DESK_MIN_COLS || rows < DESK_MIN_ROWS);
}
static bool s_res_pending;                /* the desk came on: its saved resolution at the next frame */
static int64_t s_focus_banner_us;
static int s_cols, s_rows;              /* the grid as last drawn */
static int s_last_front = -1;
static uint32_t s_pairing_op;
static tui_rect s_pairing_cancel;
static int s_icon_sel = -1;
/* Several icons selected at once (Ctrl+click, Shift+click, a rubber band
   over the ground, Ctrl+A): a bit each. It holds only while the icon with
   the keys is one of them, so everything that moves the selection the old
   way (an arrow, a letter, a menu) is a selection of one again. */
EXT_RAM_BSS_ATTR static uint32_t s_icon_mask, s_band_keep;
static uint32_t icon_bit(int i) { return i >= 0 && i < 32 ? 1u << i : 0; }
static uint32_t icon_mask(void)
{
    if (s_icon_sel < 0) return 0;
    return (s_icon_mask & icon_bit(s_icon_sel)) ? s_icon_mask : icon_bit(s_icon_sel);
}
static tui_rect band_rect(void);
EXT_RAM_BSS_ATTR static int16_t s_grp_dx[32], s_grp_dy[32];   /* a group in hand: each icon's offset from the pointer */
static int s_ptr_col = -1, s_ptr_row = -1;
static int64_t s_pointer_until;
static int s_drag, s_drag_win, s_drag_dx, s_drag_dy, s_drag_key, s_down_col, s_down_row;
static bool s_drag_moved, s_down_was_front;
static int s_native_capture = -1;
static uint8_t s_native_buttons;
static bool s_native_menu, s_native_locked;
static void native_cancel(void);
static unsigned s_outline_step;               /* moves so far: the outline's dashes march with them */
static tui_rect s_outline;
static int64_t s_last_down_us = -1;
static int s_last_down_col = -1, s_last_down_row = -1;
static bool s_attached, s_synth_down;
static int s_swipe_win = -1, s_swipe_y;
static int s_synth_col, s_synth_row;
static int s_synth_px, s_synth_py;
EXT_RAM_BSS_ATTR static int s_lat[16];
static int s_lat_n, s_lat_last = -1;
static int64_t s_lat_us;
static bool s_pressed_start;
static bool s_click_touch;
static bool s_click_dbl;                  /* the press being handled was a double-click */
/* The items themselves are ls_desk_items.c's. */
static int s_drag_icon = -1;
static int s_icon_hover = -1;
static bool s_desk_keys;                  /* the desktop has the keys: its ground was clicked last */
static int s_ctx_col = -1, s_ctx_row = -1;   /* where the desktop's menu was asked for */
/* Move and Size from the window menu, by the arrow keys. */
static int s_kbd_mode, s_kbd_win;         /* 0, 1 move, 2 size */
static tui_rect s_kbd_was;
static uint8_t s_kbd_size;
/* The window switcher (Ctrl+Tab, Alt+Tab, F6): front first, as the windows were. */
static bool s_sw_on, s_sw_sticky;
EXT_RAM_BSS_ATTR static int s_sw_ids[DK_WIN_SLOTS];
static int s_sw_n, s_sw_at;
static int64_t s_sw_us;

bool dk_click_double(void) { return s_click_dbl; }
bool dk_click_touch(void) { return s_touch_layout && s_click_touch; }
static const char *s_last_radio;          /* the receiver the tray can resume */

/* A push button under a held press draws pressed, until the pointer leaves it. */
bool dk_pressed(tui_rect r)
{
    return s_drag == DRAG_CLIENT && tui_rect_contains(r, s_down_col, s_down_row) && tui_rect_contains(r, s_ptr_col, s_ptr_row);
}

void dk_pointer(int *col, int *row)
{
    if (col) *col = s_ptr_col;
    if (row) *row = s_ptr_row;
}

/* The window whose client is being drawn: in it, only what the pointer can
   see hovers (a control under another window does not light). */
static const dk_win_t *s_draw_win;
static dk_win_t *win_at(int col, int row);
bool dk_hover(tui_rect r)
{
    if (s_drag != DRAG_NONE || dk_menu_depth() || !tui_rect_contains(r, s_ptr_col, s_ptr_row)) return false;
    return !s_draw_win || win_at(s_ptr_col, s_ptr_row) == s_draw_win;
}

bool dk_hover_in(const dk_win_t *win, tui_rect r)
{
    return s_drag == DRAG_NONE && !dk_menu_depth() && tui_rect_contains(r, s_ptr_col, s_ptr_row) &&
           win_at(s_ptr_col, s_ptr_row) == win;
}

bool dk_held(const dk_win_t *w) { return w && s_drag == DRAG_CLIENT && s_drag_win == w->id; }

/* The pointer's cell, for hover in the shell's own windows; false while it
   is busy moving a window, an icon or a title key. */
bool dk_pointer_cell(int *col, int *row)
{
    if (col) *col = s_ptr_col;
    if (row) *row = s_ptr_row;
    return s_drag == DRAG_NONE || s_drag == DRAG_CLIENT;
}

static void cancel_client_finger(void)
{
    native_cancel();
    if (s_drag != DRAG_CLIENT) return;
    ls_tui_touch_client_clear();
    s_drag = DRAG_NONE;
}

/* ------------------------------------------------------------- basics -- */

dk_win_t *dk_win(int id)
{
    for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used && s_w[i].id == id) return &s_w[i];
    return NULL;
}

dk_win_t *dk_front_win(void)
{
    for (int i = s_nz - 1; i >= 0; i--) {
        dk_win_t *w = dk_win(s_z[i]);
        if (w && w->state != LS_DESK_WIN_MIN) return w;
    }
    return NULL;
}

tui_rect dk_work(void)
{
    if (s_cols <= 0 || s_rows <= 0) {
        /* Before the desk's first frame (a window opened as the desk comes
           on): the grid as it is. A work area of nothing put every new window
           at x=-8 at its smallest size. */
        int c = 0, r = 0;
        ls_tui_geometry(&c, &r, NULL, NULL);
        return tui_rect_make(0, 0, c > 0 ? c : 0, r > 2 ? r - 2 : 0);
    }
    const int rows = s_rows > 2 ? s_rows - 2 : 0;
    return tui_rect_make(0, 0, s_cols, rows);
}

/* A menu bar sits under the title of every app window and of the shell's
   own document windows; dialogs have none. */
static const char *const BAR_NAMES[] = {"&File", "&View", "&Window", "&Help"};
#define BAR_N 4
static bool has_bar(const dk_win_t *w)
{
    /* An app that draws a menu bar of its own (a desk layout: ls_dui_bar_draw)
       carries the desk's menus in that bar; a second bar above it is noise. */
    return (w->kind == DK_APP && !w->own_bar) ||
           (w->kind == DK_SHELL && (w->shell == DK_SHELL_FOLDER || w->shell == DK_SHELL_BIN || w->shell == DK_SHELL_TASKS));
}

void dk_win_rects(const dk_win_t *w, tui_rect *outer, tui_rect *client)
{
    const tui_rect o = w->state == LS_DESK_WIN_MAX ? dk_work() : tui_rect_make(w->x, w->y, w->w, w->h);
    if (outer) *outer = o;
    if (client) {
        /* maximized keeps its frame too: both side lines, the status bar, the foot */
        *client = tui_rect_make(o.x + 1, o.y + title_height(), o.w - 2, o.h - 2 - title_height());
        if (has_bar(w) && client->h > 4) { client->y++; client->h--; }
    }
}

/* The bar's menu that is open for w (0..BAR_N-1), or -1. */
static int bar_open(const dk_win_t *w)
{
    const dk_menu_t *m = dk_menu_at(0);
    return m && w && m->id >= M_BAR_FILE && m->id <= M_BAR_HELP && m->arg == w->id ? m->id - M_BAR_FILE : -1;
}

static void cancel_client_finger(void);

/* The desk's menu `i` (0 Desk, 1 Window, 2 Help) down from the app's own bar. */
static bool own_bar_show(dk_win_t *w, int i, bool kbd)
{
    int x = 0, y = 0;
    tui_rect c;
    if (dk_compat_shell_at(w, i, &x, &y) < 0) return false;
    dk_win_rects(w, NULL, &c);
    cancel_client_finger();
    if (kbd) dk_menu_open_kbd(M_BAR_VIEW + i, w->id, c.x + x, c.y + y + 1);
    else dk_menu_open(M_BAR_VIEW + i, w->id, c.x + x, c.y + y + 1);
    return true;
}
static void bar_show(dk_win_t *w, int i, bool kbd)
{
    tui_rect c;
    dk_win_rects(w, NULL, &c);
    const int x = dk_menubar_x(c.x, BAR_NAMES, i);
    cancel_client_finger();
    if (kbd) dk_menu_open_kbd(M_BAR_FILE + i, w->id, x, c.y);
    else dk_menu_open(M_BAR_FILE + i, w->id, x, c.y);
}

static int bar_key(char ch)
{
    const char want = (char)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    for (int i = 0; i < BAR_N; i++) if (dk_label_key(BAR_NAMES[i]) == want) return i;
    return -1;
}

static uint8_t s_key_mods;
uint8_t dk_mods(void) { return s_key_mods; }

/* Display Properties' choices in the settings words: 0 the flags, 1-2 the
   item colours, 8.. the icons' places. */
enum { W_FLAGS = 0, W_COLOURS = 1, W_ICONS = 8 };
#define W_VALID 0x80000000u

static void save_prefs(const dk_prefs_t *p)
{
    dk_sys_save_theme(p->scheme);
    dk_sys_save_wallpaper(p->wall);
    dk_sys_save_word(W_FLAGS, W_VALID | (uint32_t)p->mask << 8 | (uint32_t)(p->pattern & 15) << 16 |
                     (uint32_t)(p->fit & 15) << 20 | (p->live_drag ? 1u << 24 : 0) |
                     (p->anim ? 1u << 25 : 0) | (p->labels ? 1u << 26 : 0));
    uint32_t a = 0, b = 0;
    for (int i = 0; i < 4; i++) a |= (uint32_t)((p->fg[i] & 15) | (p->bg[i] & 15) << 4) << (8 * i);
    for (int i = 4; i < DK_IT_COUNT; i++) b |= (uint32_t)((p->fg[i] & 15) | (p->bg[i] & 15) << 4) << (8 * (i - 4));
    dk_sys_save_word(W_COLOURS, a);
    dk_sys_save_word(W_COLOURS + 1, b);
}

static dk_prefs_t load_prefs(void)
{
    /* The defaults a new board starts with: Bay 95, the LakeShark mark,
       windows that move with their contents, animations on, labels on
       their own backing so any wallpaper reads. */
    dk_prefs_t p = {.scheme = 0, .wall = 5, .live_drag = true, .anim = true, .labels = true};
    const int t = dk_sys_saved_theme();
    if (t >= 0 && t < LS_DESK_THEME_COUNT) p.scheme = (uint8_t)t;
    const uint32_t f = dk_sys_saved_word(W_FLAGS);
    if (f & W_VALID) {
        p.mask = (uint8_t)(f >> 8);
        p.pattern = (uint8_t)(f >> 16 & 15);
        p.fit = (uint8_t)(f >> 20 & 15);
        p.live_drag = f >> 24 & 1;
        p.anim = f >> 25 & 1;
        p.labels = f >> 26 & 1;
        p.wall = dk_sys_saved_wallpaper();
        const uint32_t a = dk_sys_saved_word(W_COLOURS), b = dk_sys_saved_word(W_COLOURS + 1);
        for (int i = 0; i < 4; i++) { p.fg[i] = a >> (8 * i) & 15; p.bg[i] = a >> (8 * i + 4) & 15; }
        for (int i = 4; i < DK_IT_COUNT; i++) { p.fg[i] = b >> (8 * (i - 4)) & 15; p.bg[i] = b >> (8 * (i - 4) + 4) & 15; }
    }
    if (p.pattern >= 5) p.pattern = 0;
    if (p.fit >= DK_FIT_COUNT) p.fit = 0;
    return p;
}

/* ONE THEME ON THE DESK. A scheme is drawn in its own palette theme: the
   two used to be chosen apart, and a silver scheme in the Amber palette
   came out orange. A palette theme chosen anywhere else (Settings, F9,
   the console) brings the scheme made for it. */
static const ls_tui_theme_t *s_seen_theme;
/* Saved like Settings saves it; weak, as the host bench has no settings store. */
extern void settings_set_theme(int index) __attribute__((weak));

static void palette_apply(void)
{
    const ls_tui_theme_t *t = dk_scheme_theme(dk_prefs()->scheme);
    if (t && ls_tui_get_theme() != t) {
        ls_tui_set_theme(t);
        /* the desk's own palette is not one Settings knows: what it has saved stays */
        if (settings_set_theme && !dk_theme_own(t)) settings_set_theme(ls_tui_theme_index(t));
    }
    s_seen_theme = ls_tui_get_theme();
    dk_roles_sync();
}

/* An app with every cell (F11, focused mode, a grid too small for the desk)
   draws on its own black ground, where a light scheme's dark inks do not
   read: the first theme while that lasts, the scheme's own again after. */
static bool s_full_pal;
static void full_palette(bool full)
{
    if (full) {
        if (!s_full_pal && dk_theme_own(ls_tui_get_theme())) {
            /* full screen is the handheld's look: Amber's own phosphor, else the first theme */
            const ls_tui_theme_t *amber = ls_tui_theme_by_name("Amber");
            ls_tui_set_theme(dk_theme_mono(ls_tui_get_theme()) && amber ? amber : ls_tui_theme_at(0));
            s_seen_theme = ls_tui_get_theme();
            s_full_pal = true;
            dk_roles_sync();
        }
    } else if (s_full_pal) {
        s_full_pal = false;
        palette_apply();
    }
}

/* The desk is going: its own palette goes with it, and the board's screens
   get the first theme back (what Settings saved comes back at the next boot). */
static void palette_leave(void)
{
    if (dk_theme_own(ls_tui_get_theme())) ls_tui_set_theme(ls_tui_theme_at(0));
    s_full_pal = false;
}

static void palette_follow(void)
{
    const ls_tui_theme_t *t = ls_tui_get_theme();
    if (t == s_seen_theme) return;
    s_seen_theme = t;
    const char *mine = dk_scheme_palette(dk_prefs()->scheme);
    if (!t || (mine && !strcmp(mine, t->name))) return;
    for (int i = 0; i < dk_scheme_count(); i++) {
        const char *pal = dk_scheme_palette(i);
        if (pal && !strcmp(pal, t->name)) { ls_desk_set_theme(i); return; }
    }
}

/* Display Properties' OK and Apply. */
void ls_desk_apply_prefs(const dk_prefs_t *p)
{
    dk_prefs_set(p);
    dk_wall_set(p->wall);
    save_prefs(dk_prefs());
    palette_apply();
    ls_tui_invalidate();
}

void ls_desk_set_theme(int t)
{
    if (t < 0 || t >= LS_DESK_THEME_COUNT) return;
    dk_prefs_t p = *dk_prefs();
    p.scheme = (uint8_t)t;
    ls_desk_apply_prefs(&p);
}
int  ls_desk_theme(void) { return dk_prefs()->scheme; }
const char *ls_desk_theme_name(int t)
{
    return dk_scheme_name(t);
}

static int min_w(const dk_win_t *w) { return w->kind == DK_APP ? 60 + 2 : 24; }
static int min_h(const dk_win_t *w) { return w->kind == DK_APP ? 20 + 4 : has_bar(w) ? 10 : 6; }

/* ------------------------------------------------------- size presets -- */

/* An app window is not dragged to any size: free sizes broke apps (a MAP
   cannot run in a sliver). It has one of three sizes, like a monitor's
   resolutions, or it is maximized. Outer sizes; the client of each under
   the desk's menu bar is 80x24, 100x30 and 120x38 (a row more where the app
   draws its own bar). A preset larger than the work area is offered only
   when it fits; one that no longer fits (a smaller desktop) is clamped. */
static const struct { const char *name; int w, h; } SIZES[DK_SIZE_N] = {
    {"Small", 82, 28}, {"Medium", 102, 34}, {"Large", 122, 42},
};
#define DK_SIZE_DEFAULT DK_SIZE_MEDIUM       /* an app that names no minimum of its own */

const char *dk_size_name(int p) { return p >= 0 && p < DK_SIZE_N ? SIZES[p].name : "Maximized"; }
bool dk_size_fits(int p)
{
    const tui_rect work = dk_work();
    return p >= 0 && p < DK_SIZE_N && SIZES[p].w <= work.w && SIZES[p].h <= work.h;
}

/* The smallest preset the app works at (its desk_cols x desk_rows client,
   with the desk's bar), or DK_SIZE_N: maximized, nothing smaller fits. */
static int size_wanted(const dk_win_t *w)
{
    const int mc = w->app ? w->app->desk_cols : 0, mr = w->app ? w->app->desk_rows : 0;
    const int from = mc || mr ? DK_SIZE_SMALL : DK_SIZE_DEFAULT;
    for (int p = from; p < DK_SIZE_N; p++)
        if (SIZES[p].w - 2 >= mc && SIZES[p].h - 4 >= mr) return dk_size_fits(p) ? p : DK_SIZE_N;
    return DK_SIZE_N;
}

/* Keep a window on the grid, all of it: an app window at its preset's size,
   shrunk when the work area is smaller; a shell window never below its
   minimum. Nothing opens or is dragged off the edge (a window at x=-8 had
   lost its left border and the start of its title). */
static void clamp(dk_win_t *w)
{
    const tui_rect work = dk_work();
    if (w->kind == DK_APP) {
        if (w->size >= DK_SIZE_N) w->size = DK_SIZE_DEFAULT;
        w->w = SIZES[w->size].w;
        w->h = SIZES[w->size].h;
    }
    if (w->w > work.w) w->w = work.w;
    if (w->h > work.h) w->h = work.h;
    if (w->kind != DK_APP) {
        if (w->w < min_w(w)) w->w = min_w(w);
        if (w->h < min_h(w)) w->h = min_h(w);
    }
    if (w->x + w->w > work.w) w->x = work.w - w->w;
    if (w->y + w->h > work.h) w->y = work.h - w->h;
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;
}

/* A window to a preset (DK_SIZE_N: maximized). Its snapshot of another
   size is dropped; where it was left is kept for next time. */
static void remember_place(const dk_win_t *w);
static void set_size(dk_win_t *w, int p)
{
    if (!w || w->kind != DK_APP) return;
    tui_rect a, b;
    dk_win_rects(w, &a, NULL);
    if (p >= DK_SIZE_N) w->state = LS_DESK_WIN_MAX;
    else {
        w->state = LS_DESK_WIN_NORMAL;
        w->size = (uint8_t)p;
        /* grow from where it is, kept on the grid */
        clamp(w);
    }
    dk_win_rects(w, &b, NULL);
    if (a.w != b.w || a.h != b.h) {
        if (w->snap) dk_compat_forget(w);
        dk_anim_zoom(a, b);
    }
    remember_place(w);
}

/* The next preset up that fits, Small again after the largest. */
static int size_next(const dk_win_t *w)
{
    for (int k = 1; k <= DK_SIZE_N; k++) {
        const int p = (w->size + k) % DK_SIZE_N;
        if (dk_size_fits(p) || p == DK_SIZE_SMALL) return p;
    }
    return DK_SIZE_SMALL;
}

int ls_desk_size(int id)
{
    const dk_win_t *w = dk_win(id);
    if (!w || w->kind != DK_APP) return -1;
    return w->state == LS_DESK_WIN_MAX ? DK_SIZE_N : w->size;
}
void ls_desk_set_size(int id, int preset)
{
    dk_win_t *w = dk_win(id);
    if (!w || preset < 0 || preset > DK_SIZE_N) return;
    if (preset < DK_SIZE_N && !dk_size_fits(preset) && preset != DK_SIZE_SMALL) return;
    set_size(w, preset);
}

/* --------------------------------------------------------- z and focus -- */

static tui_rect task_rect(int id);
static void z_remove(int id)
{
    int k = 0;
    for (int i = 0; i < s_nz; i++) if (s_z[i] != id) s_z[k++] = s_z[i];
    s_nz = k;
}

/* Optional native runtime hooks: desk-only builds need no LAP linkage. */
#include "../ls_lap_api.h"
extern void ls_lap_input_event(const ls_input_ev_t *, int, int) __attribute__((weak));
extern void ls_lap_lifecycle(unsigned, int, int) __attribute__((weak));
static bool native_window(const dk_win_t *w) {
    return w && w->kind == DK_APP && w->app && w->app->screen &&
        !strcmp(w->app->screen->name, "APP");
}
static void native_life(const dk_win_t *w, bool shown) {
    if (!native_window(w) || !ls_lap_lifecycle) return;
    if (!shown) { s_native_capture = -1; s_native_buttons = 0; }
    ls_lap_lifecycle(shown ? LAP_INPUT_FOCUS_GAINED : LAP_INPUT_FOCUS_LOST, 0, 0); /* focus gained/lost */
    ls_lap_lifecycle(shown ? LAP_INPUT_RESUME : LAP_INPUT_PAUSE, 0, 0); /* resume/pause */
}
static void native_cancel(void) {
    if (ls_lap_input_event && native_window(dk_front_win())) {
        ls_input_ev_t reset = {.kind = LS_IEV_RELEASE_ALL};
        ls_lap_input_event(&reset, 0, 0);
    }
    s_native_capture = -1; s_native_buttons = 0;
}
static void native_input(const dk_win_t *w, const ls_input_ev_t *ev) {
    if (!native_window(w) || !ls_lap_input_event) return;
    tui_rect c = {0};
    if (!s_full && !small_desk(s_cols, s_rows)) dk_win_rects(w, NULL, &c);
    const bool contact=ev->kind>=LS_IEV_CONTACT_DOWN && ev->kind<=LS_IEV_CONTACT_UP;
    if(contact && ev->kind==LS_IEV_CONTACT_DOWN && c.w && !tui_rect_contains(c,ev->col,ev->row))return;
    const bool pointer = ev->kind >= LS_IEV_PTR_MOVE && ev->kind <= LS_IEV_WHEEL;
    const bool captured = s_native_capture == w->id && s_native_buttons;
    if (pointer && !captured && c.w && (!tui_rect_contains(c, ev->col, ev->row) ||
        (s_drag != DRAG_NONE && s_drag != DRAG_CLIENT))) return;
    if (pointer) {
        if (ev->kind == LS_IEV_PTR_DOWN && ev->button < 8) {
            s_native_capture = w->id; s_native_buttons |= 1u << ev->button;
        }
        if (ev->kind == LS_IEV_PTR_UP && ev->button < 8) s_native_buttons &= ~(1u << ev->button);
    } else if (ev->kind == LS_IEV_RELEASE_ALL || ev->kind == LS_IEV_FOCUS_LOST || ev->kind == LS_IEV_PAUSE) {
        s_native_capture = -1; s_native_buttons = 0;
    }
    ls_input_ev_t app_event = *ev;
    if (pointer) app_event.buttons = s_native_buttons;
    int cw = 0, ch = 0; ls_tui_geometry(NULL, NULL, &cw, &ch);
    ls_lap_input_event(&app_event, c.x * cw, c.y * ch);
}

void ls_desk_raise(int id)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    const bool changed = w != dk_front_win() || w->state == LS_DESK_WIN_MIN;
    if (changed) { native_life(dk_front_win(), false); cancel_client_finger(); }
    if (w->state == LS_DESK_WIN_MIN) {
        w->state = LS_DESK_WIN_NORMAL;
        tui_rect o;
        dk_win_rects(w, &o, NULL);
        dk_anim_zoom(task_rect(id), o);           /* back up out of its button */
    }
    z_remove(id);
    s_z[s_nz++] = id;
    s_icon_sel = -1;
    s_desk_keys = false;
    if (changed) native_life(w, true);
}

int ls_desk_front(void) { const dk_win_t *w = dk_front_win(); return w ? w->id : -1; }

static dk_win_t *alloc_win(bool dialog)
{
    int used = 0;
    for (int i = 0; i < DK_WIN_SLOTS; i++) used += s_w[i].used;
    if (used >= (dialog ? DK_WIN_SLOTS : LS_DESK_MAX_WIN)) return NULL;
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (!s_w[i].used) {
            memset(&s_w[i], 0, sizeof(s_w[i]));
            s_w[i].used = true;
            s_w[i].id = s_next_id++;
            return &s_w[i];
        }
    return NULL;
}

static void place_new(dk_win_t *w, int cw, int ch)
{
    const tui_rect work = dk_work();
    int n = 0;
    for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used && &s_w[i] != w) n++;
    w->w = cw + 2;
    w->h = ch + 2 + title_height() + (has_bar(w) ? 1 : 0);
    if (w->kind == DK_APP) {
        /* the smallest preset the app works at; maximized when none fits */
        const int p = size_wanted(w);
        w->size = (uint8_t)(p < DK_SIZE_N ? p : DK_SIZE_SMALL);
        if (p >= DK_SIZE_N) w->state = LS_DESK_WIN_MAX;
        w->w = SIZES[w->size].w;
        w->h = SIZES[w->size].h;
    }
    if (w->w > work.w) w->w = work.w;
    if (w->h > work.h) w->h = work.h;
    /* Cascade from the top left, a step right and down for each window,
       starting over when the next one would not fit. */
    const int step_x = 4, step_y = 2;
    const int room_x = work.w - w->w, room_y = work.h - w->h;
    int k = n % 6;
    w->x = 14 + k * step_x;
    w->y = 1 + k * step_y;
    if (w->x > room_x) w->x = room_x > 0 ? room_x : 0;
    if (w->y > room_y) w->y = room_y > 0 ? room_y : 0;
    clamp(w);
}

static void no_room(void)
{
    dk_msg("LakeShark Desktop", "Eight windows are open: that is the limit.",
           "Close one (Ctrl+F4), then open this again.");
}

static int open_app(const ls_app_t *a)
{
    if (!a || !a->screen) return -1;
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (s_w[i].used && s_w[i].kind == DK_APP && s_w[i].app == a) {
            ls_desk_raise(s_w[i].id);
            return s_w[i].id;
        }
    const int si = ls_tui_screen_index_of(a->screen);
    if (si < 0) return -1;
    dk_win_t *w = alloc_win(false);
    if (!w) { no_room(); return -1; }
    w->kind = DK_APP;
    w->app = a;
    w->screen = si;
    snprintf(w->title, sizeof(w->title), "%s", a->name ? a->name : a->id);
    snprintf(w->label, sizeof(w->label), "%s", a->name ? a->name : a->id);
    place_new(w, 115, 27);
    /* Where the owner left this app's window last time, and at which size:
       a preset at least as big as the app needs, or maximized. A size from
       before the presets (any w x h) keeps its place, not its size. */
    int px, py, pw, ph, pstate;
    if (dk_place_get(a->id, &px, &py, &pw, &ph, &pstate)) {
        const int need = size_wanted(w);
        w->x = px; w->y = py;
        for (int p = 0; p < DK_SIZE_N; p++)
            if (SIZES[p].w == pw && SIZES[p].h == ph && dk_size_fits(p) && (need >= DK_SIZE_N || p >= need)) w->size = (uint8_t)p;
        (void)pstate;                     /* it opens normal, as before: Maximize is a click away */
        clamp(w);
    }
    ls_desk_raise(w->id);
    tui_rect o;
    dk_win_rects(w, &o, NULL);
    dk_anim_zoom(task_rect(w->id), o);
    return w->id;
}

int dk_open_app_win(const ls_app_t *a) { return open_app(a); }

static void remember_place(const dk_win_t *w)
{
    if (w && w->kind == DK_APP && w->app && w->app->id)
        dk_place_put(w->app->id, w->x, w->y, w->w, w->h, w->state == LS_DESK_WIN_MAX ? LS_DESK_WIN_MAX : LS_DESK_WIN_NORMAL);
}

int ls_desk_open_app(const char *id)
{
    if (id && !strcmp(id, "studio")) return dk_open_studio();     /* desk open studio */
    if (id && !strcmp(id, "homebase")) return dk_open_home();     /* desk open homebase */
    const int window = open_app(ls_app_by_id(id));
    if (window >= 0) ls_app_request_alias(id);
    return window;
}

int dk_open_shell(int shell, const char *title, int cw, int ch)
{
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (s_w[i].used && s_w[i].kind == DK_SHELL && s_w[i].shell == shell) {
            ls_desk_raise(s_w[i].id);
            return s_w[i].id;
        }
    const bool dialog = shell == DK_SHELL_MSG || shell == DK_SHELL_PROMPT || shell == DK_SHELL_SHUTDOWN || shell == DK_SHELL_ITEM;
    dk_win_t *w = alloc_win(dialog);
    if (!w) { if (shell != DK_SHELL_MSG) no_room(); return -1; }
    w->kind = DK_SHELL;
    w->shell = (uint8_t)shell;
    snprintf(w->title, sizeof(w->title), "%s", title);
    snprintf(w->label, sizeof(w->label), "%s", title);
    place_new(w, cw, ch);
    /* Shell windows open in the middle, as dialogs do. */
    const tui_rect work = dk_work();
    w->x = (work.w - w->w) / 2;
    w->y = (work.h - w->h) / 3;
    clamp(w);
    ls_desk_raise(w->id);
    if (shell != DK_SHELL_SHUTDOWN)                   /* that one dims the desk instead */
        dk_anim_zoom(task_rect(w->id), tui_rect_make(w->x, w->y, w->w, w->h));
    return w->id;
}

int ls_desk_open_display(int tab)
{
    dk_do(A_DISPLAY, 0);
    dk_props_tab(tab);
    return ls_desk_front();
}

int ls_desk_open_shutdown(void) { return dk_open_shutdown(); }

bool ls_desk_shell_open(const char *name, int arg)
{
    if (!name) return false;
    if (!strcmp(name, "control")) dk_cpl_open(arg);
    else if (!strcmp(name, "run")) dk_run_open();
    else if (!strcmp(name, "tasks")) dk_tasks_open();
    else if (!strcmp(name, "bin")) dk_bin_open();
    else if (!strcmp(name, "folder")) dk_folder_open(NULL, -1, -1);
    else if (!strcmp(name, "keyboard")) dk_keyboard_open(true);
    else return false;
    return true;
}
void ls_desk_welcome(void) { dk_anim_splash(); }

dk_win_t *dk_win_shell(int shell)
{
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (s_w[i].used && s_w[i].kind == DK_SHELL && s_w[i].shell == shell) return &s_w[i];
    return NULL;
}

int ls_desk_open_about(void) { return dk_open_shell(DK_SHELL_ABOUT, "About LakeShark Desktop", 66, 17); }

void ls_desk_minimize(int id)
{
    dk_win_t *w = dk_win(id);
    if (!w || w->state == LS_DESK_WIN_MIN) return;
    if (s_drag_win == id) cancel_client_finger();
    tui_rect o;
    dk_win_rects(w, &o, NULL);
    native_life(w, false);
    w->state = LS_DESK_WIN_MIN;
    dk_anim_zoom(o, task_rect(id));               /* down into its button */
}

void ls_desk_maximize(int id)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    tui_rect a, b2;
    dk_win_rects(w, &a, NULL);
    w->state = w->state == LS_DESK_WIN_MAX ? LS_DESK_WIN_NORMAL : LS_DESK_WIN_MAX;
    dk_win_rects(w, &b2, NULL);
    dk_anim_zoom(a, b2);
    ls_desk_raise(id);
    remember_place(w);
}

void ls_desk_restore(int id)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    w->state = LS_DESK_WIN_NORMAL;
    ls_desk_raise(id);
}

void ls_desk_move(int id, int x, int y)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    w->x = x;
    w->y = y;
    clamp(w);
}

void ls_desk_resize(int id, int ww, int hh)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    if (w->kind == DK_APP) {
        /* no free sizes: the smallest preset at least that big, else the largest */
        int p = DK_SIZE_N - 1;
        for (int k = DK_SIZE_N - 1; k >= 0; k--) if (SIZES[k].w >= ww && SIZES[k].h >= hh) p = k;
        set_size(w, p);
        return;
    }
    w->w = ww;
    w->h = hh;
    clamp(w);
}

void ls_desk_close(int id)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    native_life(w, false);
    if (s_drag_win == id) cancel_client_finger();
    if (s_kbd_win == id) s_kbd_mode = 0;
    remember_place(w);
    if (w->kind == DK_SHELL) {
        if (w->shell == DK_SHELL_DISPLAY) dk_sheet_closed();
        dk_dialogs_closed(w);
    }
    if (w->state != LS_DESK_WIN_MIN) {
        tui_rect o;
        dk_win_rects(w, &o, NULL);
        dk_anim_zoom(o, tui_rect_make(o.x + o.w / 2 - 1, o.y + o.h / 2 - 1, 2, 2));   /* folds to its middle */
    }
    /* A shell underneath has no router screen to displace MAP. End the
       selected MAP here, before forget can clear its surface identity. */
    const bool live = dk_compat_live_id() == id;
    const bool map = w->kind == DK_APP && w->app && w->app->id && !strcmp(w->app->id, "map");
    if ((map || (live && native_window(w))) && ls_tui_screen_current() == w->screen)
        ls_tui_screen_show(0);
    dk_compat_forget(w);
    /* A card app runs while its screen is the router's: closing its window
       ends it (its leave runs), as its own close button did on the glass.
       Built-in apps keep their screen as before (a receiver keeps going and
       the tray can resume it). */
    if (live) dk_compat_release();
    z_remove(id);
    if (s_last_front == id) s_last_front = -1;
    w->used = false;
    if (s_drag_win == id) s_drag = DRAG_NONE;
    bool apps = false;
    for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used && s_w[i].kind == DK_APP) apps = true;
    if (!apps) dk_compat_release();
    if (!dk_front_win()) s_full = false;
}

void ls_desk_close_all(void)
{
    for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used) ls_desk_close(s_w[i].id);
}

int ls_desk_window_count(void) { return s_nz; }

bool ls_desk_window_at(int z, ls_desk_win_info_t *o)
{
    if (z < 0 || z >= s_nz || !o) return false;
    const dk_win_t *w = dk_win(s_z[z]);
    if (!w) return false;
    tui_rect r, c;
    dk_win_rects(w, &r, &c);
    const dk_win_t *f = dk_front_win();
    *o = (ls_desk_win_info_t){
        .id = w->id, .app = w->kind == DK_APP, .state = w->state,
        .x = r.x, .y = r.y, .w = r.w, .h = r.h, .cx = c.x, .cy = c.y, .cw = c.w, .ch = c.h,
        .front = f == w, .has_snapshot = w->snap != NULL, .title = w->title,
    };
    return true;
}

int ls_desk_alloc_blocks(void) { return dk_compat_blocks(); }

/* Open on the desk, in front or behind (minimized too): an app's services
   keep running for the windows that show what they hear (MAP). */
bool ls_desk_app_open(const char *id)
{
    if (!id || !s_on) return false;
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (s_w[i].used && s_w[i].kind == DK_APP && s_w[i].app && s_w[i].app->id && !strcmp(s_w[i].app->id, id))
            return true;
    return false;
}

bool ls_desk_radio_app_open(void)
{
    if (!s_on) return false;
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (s_w[i].used && s_w[i].kind == DK_APP && s_w[i].app && s_w[i].app->screen && s_w[i].app->screen->radio)
            return true;
    return false;
}

void ls_desk_fullscreen(bool on)
{
    ls_tui_touch_client_clear();
    s_drag = DRAG_NONE;
    const dk_win_t *f = dk_front_win();
    s_full = on && f && f->kind == DK_APP;
    if (!s_full) s_focus = false;
    ls_tui_invalidate();
}
bool ls_desk_is_fullscreen(void) { return s_full; }

/* FOCUSED MODE: the front app alone, every cell, and the UI loop on a
   20 ms period instead of 40 (compact_ui reads ls_desk_focused). Nothing
   of the desk is drawn - no wallpaper, windows, taskbar or animation - and
   the other windows keep the last frame they drew. For a game or a heavy
   app; F11 or Alt+Enter, or Ctrl+F11 again, comes back to the desk. */
void ls_desk_focus(bool on)
{
    ls_desk_fullscreen(on);
    s_focus = on && s_full;
    s_focus_banner_us = s_focus ? esp_timer_get_time() + 2500000 : 0;
}
bool ls_desk_focused(void) { return s_on && s_full && s_focus; }

/* ------------------------------------------------------- app directory -- */

static const char *const GROUP_NAMES[5] = {"Radio", "Field", "System", "User apps", "Games"};
static const char *const GROUP_IDS[3][20] = {
    {"p25", "fm", "adsb", "falls", "mesh", "subghz", "digi", "labs", "experiments", "mixrf", "meters",
     "tmach", "radio", "freqs", "lorasniff", "zigbee", "dect", "tv", NULL},
    {"map", "tiles", "gps", "compass", "fox", "rfsurvey", "notes", "sweep", "drones", "cell",
     "wardrive", "party", NULL},
    {"set", "pins", "link", "radios", "update", "store", "chat", "diag", "terminal", "files", "music",
     "packs", "routines", "rtltcp", NULL},
};

const char *dk_group_name(int g) { return g >= 0 && g < 5 ? GROUP_NAMES[g] : ""; }

static bool is_game(const ls_app_t *a)
{
    return a->cat == LS_APP_USER && (!strncmp(a->id, "lap", 3) || strstr(a->name, "CARRIER"));
}

static int listed_group(const ls_app_t *a)
{
    for (int g = 0; g < 3; g++)
        for (int i = 0; GROUP_IDS[g][i]; i++) if (!strcmp(GROUP_IDS[g][i], a->id)) return g;
    return -1;
}

int dk_group_apps(int g, const ls_app_t **out, int cap)
{
    int n = 0;
    if (g < 3) {
        for (int i = 0; GROUP_IDS[g][i] && n < cap; i++) {
            const ls_app_t *a = ls_app_by_id(GROUP_IDS[g][i]);
            if (a && a->screen) out[n++] = a;
        }
    }
    /* A built-in this list does not name still appears, at the end of Radio,
       as HOME does it; user apps and games by their category. */
    for (int i = 0; i < ls_app_count() && n < cap; i++) {
        const ls_app_t *a = ls_app_at(i);
        if (!a || !a->screen || !strcmp(a->id, "home") || strstr(a->id, "-design")) continue;
        if (a->cat == LS_APP_USER) {
            if ((g == 4) == is_game(a) && g >= 3) out[n++] = a;
        } else if (g == 0 && listed_group(a) < 0) {
            out[n++] = a;
        }
    }
    return n;
}

const char *dk_app_label(const ls_app_t *a)
{
    for (int i = 0; i < DK_WIN_SLOTS; i++)
        if (s_w[i].used && s_w[i].kind == DK_APP && s_w[i].app == a && s_w[i].label[0]) {
            const char *l = s_w[i].label;
            const size_t n = strlen(a->name);
            if (!strncmp(l, a->name, n) && l[n] == ' ') return l + n + 1;   /* the name is the row's */
            return "open";
        }
    return NULL;
}

/* ------------------------------------------------------------- actions -- */

static void rename_done(const char *text, int ctx);
static uint8_t hue_fg(uint8_t hue, bool on_select);
static uint8_t on(uint8_t attr, uint8_t fg);
static tui_rect task_rect(int id);
static void layout_windows(int how);
static void kbd_drag_begin(int id, bool size);

void dk_do(int act, int arg)
{
    dk_win_t *w = dk_win(arg);
    switch (act) {
    case A_OPEN_APP: open_app(arg >= 0 ? ls_app_at(arg) : NULL); break;
    case A_THEME: ls_desk_set_theme(arg); break;
    case A_ABOUT: ls_desk_open_about(); break;
    case A_DISPLAY:
        dk_props_open();
        dk_open_shell(DK_SHELL_DISPLAY, "Display Properties", 66, 25);
        break;
    case A_SHUTDOWN: dk_open_shutdown(); break;
    case A_STUDIO: dk_open_studio(); break;
    case A_HOMEBASE: dk_open_home(); break;
    case A_DESK_OFF: ls_desk_set_enabled(false); break;
    case A_ARRANGE: case A_ARRANGE_HOW:
        /* back to the columns (forgetting where they were dragged), by name, or lined up */
        dk_items_arrange(act == A_ARRANGE ? DK_ARR_RESET : arg);
        s_icon_sel = -1;
        break;
    case A_WIN_RESTORE: ls_desk_restore(arg); break;
    case A_WIN_MIN: ls_desk_minimize(arg); break;
    case A_KEYBOARD: dk_keyboard_open(true); break;
    case A_BT_ON: dk_bt_on(); break;
    case A_PHONE: dk_open_shell(DK_SHELL_PHONE, "PHONE TRACKPAD", 42, 21); break;
    case A_WIN_MAX: ls_desk_maximize(arg); break;
    case A_WIN_CLOSE: ls_desk_close(arg); break;
    case A_WIN_FULL: ls_desk_raise(arg); ls_desk_fullscreen(true); break;
    case A_WIN_FOCUS: ls_desk_raise(arg); ls_desk_focus(true); break;
    case A_BACK:
        if (w) {
            ls_desk_raise(arg);
            if (!dk_compat_key(LS_TK_ESC, 0) && ls_tui_screen_cell_back()) ls_desk_close(arg);
        }
        break;
    case A_OPTIONS: if (w) { ls_desk_raise(arg); dk_compat_key(LS_TK_CHAR, 'o'); } break;
    case A_LOCK: ls_tui_set_locked(true); break;
    case A_PARK: ls_tui_radio_want(NULL); break;
    case A_CLOSE_ALL: ls_desk_close_all(); break;
    case A_VOL_SET: dk_sys_set_volume(arg); break;
    case A_VOL_STEP: { const int v = dk_sys_volume(); if (v >= 0) dk_sys_set_volume(v + arg); break; }
    case A_MUTE: dk_sys_set_mute(arg != 0); break;
    case A_RX_RESUME: if (s_last_radio) ls_tui_radio_want(s_last_radio); break;
    case A_WALLPAPER: dk_wall_set((uint32_t)arg); break;
    case A_ITEM_OPEN: dk_items_open(arg); break;
    case A_ITEM_RENAME: {
        const dk_icon_t *it = dk_items_at(arg);
        if (it) dk_prompt("Rename", "A new name for this icon:", dk_items_label(it), 15, rename_done, arg);
        break;
    }
    case A_ITEM_DELETE: {
        /* one of several selected: all of them go (from the last, as the rest move up) */
        const uint32_t m = (icon_mask() & icon_bit(arg)) ? icon_mask() : icon_bit(arg);
        bool kept = false;
        for (int i = dk_items_count() - 1; i >= 0; i--)
            if ((m & icon_bit(i)) && !dk_items_delete(i)) kept = true;
        if (kept) dk_msg("Delete", m == icon_bit(arg) ? "That one stays on the desktop." : "One of them stays on the desktop.",
                         "It is the way back to everything else.");
        s_icon_sel = -1;
        s_icon_mask = 0;
        break;
    }
    case A_ITEM_PROPS: dk_item_props_open(arg); break;
    case A_NEW_APP: dk_pick_open(s_ctx_col, s_ctx_row); break;
    case A_NEW_FILE: dk_folder_open(NULL, s_ctx_col, s_ctx_row); break;
    case A_PIN_APP: {
        const ls_app_t *a = ls_app_at(arg);
        if (a && dk_items_add(DKI_APP, 0, a->id, "", -1, -1) < 0 && dk_items_count() >= DK_ICON_MAX)
            dk_msg("New Shortcut", "The desktop is full.", "Delete an icon, or empty the Recycle Bin.");
        break;
    }
    case A_GADGET: dk_shell_set_gadgets(dk_shell_gadgets() ^ arg); break;
    case A_CPL: dk_cpl_open(arg); break;
    case A_RUN: dk_run_open(); break;
    case A_TASKS: dk_tasks_open(); break;
    case A_BIN: dk_bin_open(); break;
    case A_FOLDER: dk_folder_open(NULL, -1, -1); break;
    case A_CASCADE: layout_windows(0); break;
    case A_TILE: layout_windows(arg); break;
    case A_MIN_ALL: {
        /* everything down to the bar; again, and they come back */
        bool any = false;
        for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used && s_w[i].state != LS_DESK_WIN_MIN) any = true;
        if (any) {
            for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used) ls_desk_minimize(s_w[i].id);
            s_desk_keys = true;
        } else {
            for (int i = 0; i < s_nz; i++) { dk_win_t *m = dk_win(s_z[i]); if (m) m->state = LS_DESK_WIN_NORMAL; }
            if (s_nz) ls_desk_raise(s_z[s_nz - 1]);
        }
        break;
    }
    case A_KICK:
        if (ls_rterm_web_kick) ls_rterm_web_kick();
        if (ls_rterm_kick) ls_rterm_kick();
        break;
    case A_DLG: dk_dialogs_cmd(arg); break;
    case A_WIN_MOVE: kbd_drag_begin(arg, false); break;
    case A_WIN_SIZE: kbd_drag_begin(arg, true); break;
    case A_WIN_PRESET: {
        /* arg: window * 4 + preset, 3 maximized */
        dk_win_t *pw = dk_win(arg / 4);
        if (pw) { set_size(pw, arg % 4 >= DK_SIZE_N ? DK_SIZE_N : arg % 4); ls_desk_raise(pw->id); }
        break;
    }
    case A_KEYS: {
        /* The app's keys, which used to fill the status bar: in a box, split
           at the gap nearest the middle. */
        const char *hint = w && w->kind == DK_APP && w->app && w->app->screen ? w->app->screen->hint : NULL;
        char a[96] = "", b[96] = "";
        if (!hint || !hint[0]) snprintf(a, sizeof(a), "This window has no keys of its own.");
        else {
            const int len = (int)strlen(hint);
            int cut = -1;
            for (int i = 0; i + 1 < len; i++)
                if (hint[i] == ' ' && hint[i + 1] == ' ' && (cut < 0 || abs(i - len / 2) < abs(cut - len / 2))) cut = i;
            if (len <= 40 || cut < 0) snprintf(a, sizeof(a), "%s", hint);
            else {
                snprintf(a, sizeof(a), "%.*s", cut, hint);
                const char *rest = hint + cut;
                while (*rest == ' ') rest++;
                snprintf(b, sizeof(b), "%s", rest);
            }
        }
        char title[48];
        snprintf(title, sizeof(title), "%s Keys", w ? w->title : "");
        dk_msg(title, a, b);
        break;
    }
    default: break;
    }
}

bool dk_net_viewer(void)
{
    if (!ls_rterm_status) return false;
    ls_rterm_status_t rs;
    ls_rterm_status(&rs);
    return rs.web_client || (rs.client && rs.authed);
}

static void rename_done(const char *text, int ctx)
{
    if (text && text[0]) dk_items_rename(ctx, text);
}

/* Cascade (0), side by side (1) or stacked (2): every window on screen. */
static void layout_windows(int how)
{
    const tui_rect work = dk_work();
    int ids[DK_WIN_SLOTS], n = 0;
    for (int i = 0; i < s_nz; i++) {
        const dk_win_t *w = dk_win(s_z[i]);
        if (w && w->state != LS_DESK_WIN_MIN && !(w->kind == DK_SHELL && w->shell == DK_SHELL_SHUTDOWN)) ids[n++] = w->id;
    }
    if (!n) return;
    int cols = 1, rows = 1;
    if (how == 1) {
        /* as many columns as an app's narrowest window allows, then rows */
        cols = work.w / 62 > 0 ? work.w / 62 : 1;
        if (cols > n) cols = n;
        rows = (n + cols - 1) / cols;
    } else if (how == 2) {
        rows = work.h / 23 > 0 ? work.h / 23 : 1;
        if (rows > n) rows = n;
        cols = (n + rows - 1) / rows;
    }
    for (int k = 0; k < n; k++) {
        dk_win_t *w = dk_win(ids[k]);
        const int ow = w->w, oh = w->h;
        w->state = LS_DESK_WIN_NORMAL;
        if (!how) {
            w->x = 2 + (k % 8) * 4;
            w->y = (k % 8) * 2;
        } else {
            const int tw = work.w / cols, th = work.h / rows;
            w->x = (k % cols) * tw;
            w->y = (k / cols) * th;
            if (w->kind == DK_APP) {
                /* app windows keep to the presets: the largest that fits its tile */
                w->size = DK_SIZE_SMALL;
                for (int p = 0; p < DK_SIZE_N; p++) if (SIZES[p].w <= tw && SIZES[p].h <= th) w->size = (uint8_t)p;
            } else {
                w->w = tw;
                w->h = th;
                if (k == n - 1 && how == 1 && rows > 1) w->w = work.w - w->x;      /* the last takes what is left of its row */
            }
        }
        clamp(w);
        if (w->w != ow || w->h != oh) dk_compat_forget(w);
        remember_place(w);
    }
}

/* Move or Size by keys: the arrows step the window, Enter keeps it, Esc puts
   it back where it was. */
static void kbd_drag_begin(int id, bool size)
{
    dk_win_t *w = dk_win(id);
    if (!w) return;
    if (w->state != LS_DESK_WIN_NORMAL) w->state = LS_DESK_WIN_NORMAL;
    ls_desk_raise(id);
    s_kbd_mode = size ? 2 : 1;
    s_kbd_win = id;
    s_kbd_was = tui_rect_make(w->x, w->y, w->w, w->h);
    s_kbd_size = w->size;
}

static bool kbd_drag_key(ls_tk_t k)
{
    dk_win_t *w = dk_win(s_kbd_win);
    if (!w) { s_kbd_mode = 0; return false; }
    const int dx = k == LS_TK_LEFT ? -2 : k == LS_TK_RIGHT ? 2 : 0, dy = k == LS_TK_UP ? -1 : k == LS_TK_DOWN ? 1 : 0;
    if (dx || dy) {
        const int ow = w->w, oh = w->h;
        if (s_kbd_mode == 1) { w->x += dx; w->y += dy; }
        else if (w->kind == DK_APP) {
            /* no free size: Right or Down the next preset up, Left or Up the next down */
            int p = w->size + (dx > 0 || dy > 0 ? 1 : -1);
            while (p > 0 && p < DK_SIZE_N && !dk_size_fits(p)) p += dx > 0 || dy > 0 ? 1 : -1;
            if (p >= 0 && p < DK_SIZE_N && (dk_size_fits(p) || p == DK_SIZE_SMALL)) w->size = (uint8_t)p;
        } else { w->w += dx; w->h += dy; }
        clamp(w);
        const tui_rect work = dk_work();
        if (w->x + w->w > work.w && s_kbd_mode == 2) w->w = work.w - w->x;
        if (w->y + w->h > work.h && s_kbd_mode == 2) w->h = work.h - w->y;
        if (w->w != ow || w->h != oh) dk_compat_forget(w);
        s_outline_step++;
        return true;
    }
    if (k == LS_TK_ESC) {
        if (w->w != s_kbd_was.w || w->h != s_kbd_was.h) dk_compat_forget(w);
        w->x = s_kbd_was.x; w->y = s_kbd_was.y; w->w = s_kbd_was.w; w->h = s_kbd_was.h;
        if (w->kind == DK_APP) w->size = s_kbd_size;
        s_kbd_mode = 0;
    } else if (k == LS_TK_ENTER) {
        s_kbd_mode = 0;
        remember_place(w);
    }
    return true;                                  /* nothing else while a window is in hand */
}

/* ------------------------------------------------------------ switcher -- */

static void switch_commit(bool go)
{
    if (!s_sw_on) return;
    s_sw_on = false;
    if (go && s_sw_at >= 0 && s_sw_at < s_sw_n && dk_win(s_sw_ids[s_sw_at])) ls_desk_raise(s_sw_ids[s_sw_at]);
}

static void switch_step(int dir, bool sticky)
{
    if (!s_sw_on) {
        cancel_client_finger();                   /* a finger held in the app does not outlive the switch */
        s_sw_n = 0;
        for (int i = s_nz - 1; i >= 0; i--) if (dk_win(s_z[i])) s_sw_ids[s_sw_n++] = s_z[i];
        if (!s_sw_n) return;
        s_sw_on = true;
        s_sw_at = 0;
        /* with the desktop in front, the first step is the window on top */
        if (s_desk_keys || !dk_front_win()) s_sw_at = dir > 0 ? -1 : 0;
    }
    s_sw_sticky = sticky;
    s_sw_at = (s_sw_at + dir + s_sw_n) % s_sw_n;
    s_sw_us = esp_timer_get_time();
}

static void draw_switcher(tui_surface *sf)
{
    if (!s_sw_on) return;
    /* A key that sends no release (F6, a keyboard on the board) commits by
       itself a moment after the last step; a held Ctrl or Alt on its release. */
    if (esp_timer_get_time() - s_sw_us > (s_sw_sticky ? 900000 : 6000000)) { switch_commit(true); return; }
    int wide = 24;
    for (int i = 0; i < s_sw_n; i++) {
        const dk_win_t *w = dk_win(s_sw_ids[i]);
        if (w && dk_text_len(w->label) + 8 > wide) wide = dk_text_len(w->label) + 8;
    }
    const tui_rect all = tui_surface_rect(sf);
    const tui_rect r = tui_rect_make((s_cols - wide) / 2, (s_rows - s_sw_n - 4) / 2, wide, s_sw_n + 4);
    dk_fill(sf, tui_rect_intersect(all, r), dk_attr(R_MENU));
    dk_frame(sf, all, r, true);
    dk_text(sf, r, r.x + 2, r.y + 1, "Switch to", dk_attr(R_STRONG));
    for (int i = 0; i < s_sw_n; i++) {
        const dk_win_t *w = dk_win(s_sw_ids[i]);
        if (!w) continue;
        const int y = r.y + 2 + i;
        const bool sel = i == s_sw_at;
        const uint8_t face = sel ? dk_attr(R_SELECT) : dk_attr(R_MENU);
        const tui_rect row = tui_rect_make(r.x + 1, y, r.w - 2, 1);
        if (sel) dk_fill(sf, row, face);
        const uint8_t hue = w->app ? hue_fg(w->app->hue, sel) : hue_fg(TUI_YELLOW, sel);
        ls_box_put(sf, row, r.x + 2, y, w->state == LS_DESK_WIN_MIN ? LS_SHAPE_SQUARE : LS_SHAPE_DOT, on(face, hue));
        dk_text(sf, row, r.x + 4, y, w->label[0] ? w->label : w->title, face);
    }
    dk_text(sf, r, r.x + 2, r.y + r.h - 2, "Tab next  Enter  Esc", dk_attr(R_DISABLED));
}

/* --------------------------------------------------------------- icons -- */

/* The items themselves are ls_desk_items.c's. */

static void draw_desktop_cells(tui_surface *sf);

/* The desktop ground and icons cost ~4.5 ms a frame on the Nano and change
   only with what is in this key: drawn once, then copied. */
static void draw_desktop(tui_surface *sf)
{
    static struct {
        int w, rows, sel, anim;
        uint32_t wall;
        dk_prefs_t prefs;
        const void *theme;
        bool day;
        uint8_t desk, text, select;
        tui_rect work;
        uint32_t items;
        int hover;
        uint32_t mask;
    } key, now;
    static tui_cell *cells;
    static size_t cells_n;
    const size_t n = (size_t)sf->w * (s_rows - 1);
    if (!dk_wall_still() || s_rows < 2 || n > (size_t)sf->w * sf->h) { cells_n = 0; draw_desktop_cells(sf); return; }
    memset(&now, 0, sizeof(now));
    now.w = sf->w; now.rows = s_rows; now.sel = s_icon_sel; now.mask = icon_mask();
    now.anim = s_icon_sel >= 0 ? dk_anim_icon_progress(s_icon_sel) : 0;
    now.wall = dk_wall_current(); now.prefs = *dk_prefs();
    now.theme = ls_tui_get_theme(); now.day = ls_tui_daylight();
    now.desk = dk_attr(R_DESK); now.text = dk_attr(R_DESK_TEXT); now.select = dk_attr(R_SELECT);
    now.work = dk_work();
    now.items = dk_items_serial(); now.hover = s_drag == DRAG_NONE ? s_icon_hover : -1;
    if (cells && cells_n == n && !memcmp(&key, &now, sizeof(now))) {
        memcpy(sf->back, cells, n * sizeof(tui_cell));
        return;
    }
    draw_desktop_cells(sf);
    if (cells_n != n) {
        heap_caps_free(cells);
        cells = ls_mem_plain(heap_caps_malloc(n * sizeof(tui_cell), MALLOC_CAP_SPIRAM));
        cells_n = 0;
    }
    if (!cells) return;
    memcpy(cells, sf->back, n * sizeof(tui_cell));
    cells_n = n;
    memcpy(&key, &now, sizeof(key));
}

static void draw_desktop_cells(tui_surface *sf)
{
    const tui_rect work = dk_work();
    dk_wall_draw(sf, tui_rect_make(0, 0, s_cols, s_rows - 1));
    dk_items_draw(sf, work, s_icon_sel, icon_mask(), s_drag == DRAG_NONE ? s_icon_hover : -1);

}

/* ------------------------------------------------------------- windows -- */

static void title_keys(const dk_win_t *w, tui_rect o, int *kmin, int *kmax, int *kclose)
{
    const int kw = title_key_width();
    *kclose = o.x + o.w - kw;
    /* a dialog of fixed size has no maximize key */
    const bool fixed = w->kind == DK_SHELL && (w->shell == DK_SHELL_ABOUT || w->shell == DK_SHELL_MSG ||
                                               w->shell == DK_SHELL_PROMPT || w->shell == DK_SHELL_ITEM);
    *kmax = !fixed ? *kclose - kw : -1;
    *kmin = (*kmax >= 0 ? *kmax : *kclose) - kw;
}

/* An app window's size key, left of minimize: its preset's letter, the
   presets in a list under it. -1 for a shell window. */
static int title_size_key(const dk_win_t *w, tui_rect o)
{
    int kmin, kmax, kclose;
    title_keys(w, o, &kmin, &kmax, &kclose);
    return !s_touch_layout && w->kind == DK_APP && kmin - 4 > o.x + 12 ? kmin - 4 : -1;
}
static int title_key_at(const dk_win_t *w, tui_rect o, int col)
{
    int kmin, kmax, kclose;
    title_keys(w, o, &kmin, &kmax, &kclose);
    const int ks = title_size_key(w, o);
    const int kw = title_key_width();
    return col >= kclose && col < kclose + kw ? KEY_CLOSE : kmax >= 0 && col >= kmax && col < kmax + kw ? KEY_MAX
         : col >= kmin && col < kmin + kw ? KEY_MIN : ks >= 0 && col >= ks && col < ks + kw ? KEY_SIZE : 0;
}
/* The grip: the window's bottom right corner cell exactly, on an app window
   while it is not maximized. A click there steps the size presets. */
static bool on_grip(const dk_win_t *w, tui_rect o, int col, int row)
{
    return !s_touch_layout && w->kind == DK_APP && w->state != LS_DESK_WIN_MAX && col == o.x + o.w - 1 && row == o.y + o.h - 1;
}

/* Each app's mark in its title, in its hue. */
static int app_glyph(const ls_app_t *a)
{
    static const struct { const char *id; int cp; } G[] = {
        {"fm", '~'}, {"p25", 0x256B}, {"adsb", LS_SHAPE_UP}, {"map", '#'}, {"mesh", LS_BOX_DIAG_X},
        {"diag", LS_SHAPE_CHECK}, {"sweep", '*'}, {"rec", LS_SHAPE_DOT}, {"drones", 0x256C},
        {"gps", '+'}, {"set", '='}, {"terminal", '>'}, {"link", '&'}, {"radios", LS_SHAPE_RIGHT},
        {"subghz", LS_BOX_DBL_H}, {"music", LS_BOX_DBL_V},
    };
    for (unsigned i = 0; i < sizeof(G) / sizeof(G[0]); i++) if (!strcmp(G[i].id, a->id)) return G[i].cp;
    return LS_SHAPE_DOT;
}

/* A title key: a raised cap on the front window, lit under the pointer
   (with a glint the moment it arrives), flashing as it is let go; on a
   back window just its mark in the band's colours. */
static int s_hover_win = -1, s_hover_key;
static int64_t s_hover_us;
static void title_key(tui_surface *sf, tui_rect clip, const dk_win_t *w, int x, int y, int cp, int key,
                      bool front, uint8_t quiet, bool pressed)
{
    if (!front) {
        tui_put_char(sf, clip, x, y, '[', quiet);
        if (cp < 0x80) tui_put_char(sf, clip, x + 1, y, (char)cp, quiet);
        else ls_box_put(sf, clip, x + 1, y, cp, quiet);
        tui_put_char(sf, clip, x + 2, y, ']', quiet);
        return;
    }
    const bool hover = key && s_hover_win == w->id && s_hover_key == key && s_drag == DRAG_NONE;
    const int flash = dk_anim_key_progress(w->id, key);
    uint8_t cap = dk_attr(R_KEY);
    if (pressed || flash < 1000) cap = dk_attr(R_SELECT);
    else if (hover) cap = esp_timer_get_time() - s_hover_us < 120000 && dk_prefs()->anim ? dk_attr(R_SELECT) : dk_attr(R_TASKHOVER);
    const uint8_t glyph = key == KEY_CLOSE && !pressed && flash >= 1000 && !hover ? (uint8_t)((cap & 0xF0) | (dk_attr(R_CLOSE) & 0x0F)) : cap;
    if (s_touch_layout) dk_fill(sf, tui_rect_intersect(clip, tui_rect_make(x, y, title_key_width(), title_height())), cap);
    tui_put_char(sf, clip, x, y, '[', cap);
    if (cp < 0x80) tui_put_char(sf, clip, x + 1 + (pressed ? 0 : 0), y, (char)cp, glyph);
    else ls_box_put(sf, clip, x + 1, y, cp, glyph);
    tui_put_char(sf, clip, x + 2, y, ']', cap);
}

static const char *status_text(const dk_win_t *w, bool front, char *buf, size_t cap)
{
    if (w->kind == DK_SHELL) return front && w->shell != DK_SHELL_KEYBOARD && w->shell != DK_SHELL_PHONE ? "ready" : "";
    if (front) {
        const char *hint = w->app && w->app->screen ? w->app->screen->hint : NULL;
        return hint && hint[0] ? hint : "running";
    }
    const char *radio = w->app && w->app->screen ? w->app->screen->radio : NULL;
    const char *claimed = ls_tui_radio_claimed();
    if (radio && claimed && !strcmp(radio, claimed)) {
        snprintf(buf, cap, "receiving %s, view paused", radio);
        return buf;
    }
    return "paused - click to resume";
}

/* Which window's app holds the receiver now (its screen's radio is the
   claimed mode), or NULL. */
static const dk_win_t *radio_owner(const char *claimed)
{
    if (!claimed) return NULL;
    for (int i = 0; i < DK_WIN_SLOTS; i++) {
        const dk_win_t *u = &s_w[i];
        if (u->used && u->kind == DK_APP && u->app && u->app->screen && u->app->screen->radio &&
            !strcmp(u->app->screen->radio, claimed)) return u;
    }
    return NULL;
}

/* One status bar of panes, as a Windows 98 program has: what the app says
   (or that it is paused), who holds the receiver, the window's size. The
   app's key hint is no longer here: it is under Help > Keys. */
static void draw_status(tui_surface *sf, const dk_win_t *w, bool front, tui_rect clip, tui_rect row, tui_rect c)
{
    const tui_rect srow = tui_rect_intersect(clip, row);
    const int sy = row.y;
    dk_fill(sf, srow, dk_attr(R_FACE));
    char buf[100], pane[3][100];
    uint8_t ink[3];
    int n = 0;
    const char *st = status_text(w, front, buf, sizeof(buf));
    if (w->kind == DK_APP && front) {
        /* what the app says of itself: its status line, else its live line (a frequency, a count) */
        const char *left = ls_tui_status_left();
        char live[24];
        const char *lv = w->app ? dk_live_line(w->app, live, sizeof(live)) : NULL;
        if (left && left[0]) st = left;
        else if (lv && lv[0]) { snprintf(buf, sizeof(buf), "%.20s %.24s", w->title, lv); st = buf; }
        else st = "Ready";
    }
    snprintf(pane[n], sizeof(pane[n]), "%.99s", st);
    ink[n++] = dk_attr(R_FACE);
    if (w->kind == DK_APP) {
        /* the receiver: this window has it, another window has it, or it is parked */
        const char *claimed = ls_tui_radio_claimed();
        const char *mine = w->app && w->app->screen ? w->app->screen->radio : NULL;
        const dk_win_t *own = radio_owner(claimed);
        if (claimed && own == w) {
            snprintf(pane[n], sizeof(pane[n]), "Radio: %s here", claimed);
            ink[n++] = dk_attr(R_GOOD);
        } else if (claimed) {
            if (own && strcmp(own->title, claimed)) snprintf(pane[n], sizeof(pane[n]), "Radio: %.12s in %.20s", claimed, own->title);
            else snprintf(pane[n], sizeof(pane[n]), "Radio: %s", claimed);
            ink[n++] = mine ? dk_attr(R_WARN) : dk_attr(R_INFO);
        } else if (mine) {
            snprintf(pane[n], sizeof(pane[n]), "Radio: parked");
            ink[n++] = dk_attr(R_FACE);
        }
        /* The app's area under the menu bar, whoever draws the bar (an app
           with its own bar has it inside its client: P25 said 100x31). */
        const int ah = c.h - (w->kind == DK_APP && w->own_bar ? 1 : 0);
        if (w->state == LS_DESK_WIN_MAX) snprintf(pane[n], sizeof(pane[n]), "Maximized %dx%d", c.w, ah);
        else snprintf(pane[n], sizeof(pane[n]), "%s %dx%d", SIZES[w->size < DK_SIZE_N ? w->size : 0].name, c.w, ah);
        ink[n++] = dk_attr(R_STRONG);
    }
    /* the right-hand panes from the right edge in; the first takes what is left */
    int right = srow.x + srow.w - 1;
    for (int i = n - 1; i >= 1; i--) {
        const int len = dk_text_len(pane[i]);
        if (right - len - 3 < srow.x + 12) break;
        dk_text(sf, srow, right - len, sy, pane[i], ink[i]);
        right -= len + 2;
        ls_box_put(sf, srow, right, sy, LS_BOX_V, dk_attr(R_SHADOW));
        right -= 1;
    }
    dk_text(sf, tui_rect_intersect(srow, tui_rect_make(srow.x, sy, right - srow.x, 1)), srow.x + 1, sy, pane[0], ink[0]);
}

static void draw_window(tui_surface *sf, dk_win_t *w, bool front)
{
    tui_rect o, c;
    dk_win_rects(w, &o, &c);
    const tui_rect work = dk_work();
    const tui_rect clip = tui_rect_intersect(o, work);
    const bool max = w->state == LS_DESK_WIN_MAX;
    /* Title bar: one band. */
    const uint8_t ta = dk_attr(front ? R_TITLE_ON : R_TITLE_OFF);
    dk_fill(sf, tui_rect_intersect(tui_rect_make(o.x, o.y, o.w, title_height()), work), ta);
    /* A back window's keys sit quietly in its band: no white caps, no red
       cross floating beside the front window. */
    const uint8_t quiet = (uint8_t)((ta & 0xF0) | (TUI_ATTR_FG(ta)));
    title_key(sf, clip, w, o.x, o.y, '-', 0, front, quiet, 0);
    {
        int cp = LS_SHAPE_SQUARE;
        uint8_t hue = TUI_YELLOW | TUI_BRIGHT;
        if (w->kind == DK_APP && w->app) { cp = app_glyph(w->app); hue = (uint8_t)(w->app->hue | TUI_BRIGHT); }
        const uint8_t ga = dk_fit(hue, TUI_ATTR_BG(ta), 30);      /* its hue where that shows on the band, else the title's ink */
        if (cp < 0x80) tui_put_char(sf, clip, o.x + 4, o.y, (char)cp, ga);
        else ls_box_put(sf, clip, o.x + 4, o.y, cp, ga);
    }
    int kmin, kmax, kclose;
    title_keys(w, o, &kmin, &kmax, &kclose);
    char title[64];
    snprintf(title, sizeof(title), "%s", w->title);      /* the size is in the status bar */
    const int ksize = title_size_key(w, o);
    const tui_rect tclip = tui_rect_intersect(clip, tui_rect_make(o.x + 6, o.y, (ksize >= 0 ? ksize : kmin) - o.x - 7, 1));
    dk_text(sf, tclip, o.x + 6, o.y, title, ta);
    const bool pressing = s_drag == DRAG_KEY && s_drag_win == w->id;
    if (ksize >= 0) {
        /* S, M or L: the preset; the list of them comes down from it */
        const dk_menu_t *m0 = dk_menu_at(0);
        const bool down = m0 && m0->id == M_WINSIZE && m0->arg == w->id;
        title_key(sf, clip, w, ksize, o.y, max ? '#' : SIZES[w->size < DK_SIZE_N ? w->size : 0].name[0], KEY_SIZE, front,
                  quiet, down);
    }
    title_key(sf, clip, w, kmin, o.y, 0x2501, KEY_MIN, front, quiet, pressing && s_drag_key == KEY_MIN);
    if (kmax >= 0)
        title_key(sf, clip, w, kmax, o.y, max ? LS_SHAPE_RESTORE : LS_SHAPE_SQUARE, KEY_MAX, front, quiet,
                  pressing && s_drag_key == KEY_MAX);
    title_key(sf, clip, w, kclose, o.y, LS_SHAPE_TIMES, KEY_CLOSE, front, quiet, pressing && s_drag_key == KEY_CLOSE);
    /* Sides and bottom: the face out to the window's outer edge, the line
       on it: left HILITE, right and bottom SHADOW. A solid frame. */
    const int sy = o.y + o.h - 2;
    {
        const uint8_t face = dk_attr(R_FACE);
        dk_fill(sf, tui_rect_intersect(tui_rect_make(o.x, o.y + title_height(), 1, o.h - title_height()), clip), face);
        dk_fill(sf, tui_rect_intersect(tui_rect_make(o.x + o.w - 1, o.y + title_height(), 1, o.h - title_height()), clip), face);
        dk_fill(sf, tui_rect_intersect(tui_rect_make(o.x, o.y + o.h - 1, o.w, 1), clip), face);
        for (int i = title_height(); i < o.h - 1; i++) {
            dk_edge_put(sf, clip, o.x, o.y + i, LS_EDGE_L, R_HILITE);
            dk_edge_put(sf, clip, o.x + o.w - 1, o.y + i, LS_EDGE_R, R_SHADOW);
        }
        for (int i = 1; i < o.w - 1; i++) dk_edge_put(sf, clip, o.x + i, o.y + o.h - 1, LS_EDGE_B, R_SHADOW);
        dk_edge_put(sf, clip, o.x, o.y + o.h - 1, LS_EDGE_BL, R_HILITE);
        dk_edge_put(sf, clip, o.x + o.w - 1, o.y + o.h - 1, LS_EDGE_BR, R_SHADOW);
    }
    if (on_grip(w, o, o.x + o.w - 1, o.y + o.h - 1)) {
        /* The grip, on the corner cell itself (the edges do not size: the
           presets do). It lights under the pointer: a click steps the size. */
        const bool lit = front && s_drag == DRAG_NONE && !dk_menu_depth() && on_grip(w, o, s_ptr_col, s_ptr_row);
        ls_braille_put(sf, clip, o.x + o.w - 1, o.y + o.h - 1, (int16_t)0x28F8, lit ? dk_attr(R_SELECT) : dk_attr(R_SHADOW));
    }
    if (has_bar(w))
        dk_menubar(sf, tui_rect_intersect(clip, tui_rect_make(c.x, c.y - 1, c.w, 1)), c.x, c.y - 1, c.w, BAR_NAMES, BAR_N,
                   bar_open(w), front && !s_desk_keys);
    /* Status bar. */
    /* The client. */
    const tui_rect cclip = tui_rect_intersect(c, work);
    if (w->kind == DK_SHELL) {
        dk_fill(sf, cclip, dk_attr(R_FACE));
        s_draw_win = w;
        dk_shell_draw(sf, w, c, cclip, front);
        s_draw_win = NULL;
    } else if (front) {
        static bool again;
        const bool own_was = w->own_bar;
        dk_compat_shell_open = w->own_bar ? bar_open(w) - 1 : -1;
        dk_compat_draw_live(sf, w, c, cclip);
        if (w->own_bar != own_was && !again) {
            /* The app's page gained or lost its own menu bar: the desk's bar
               goes or comes back, in this same frame, so no page is ever
               shown a row out of place or with two bars. */
            if (bar_open(w) >= 0) dk_menu_close_all();
            again = true;
            draw_window(sf, w, front);
            again = false;
            return;
        }
        /* The app's line, for its taskbar button. */
        const char *left = ls_tui_status_left();
        char line[sizeof(w->label)];
        if (left && left[0] && !strncasecmp(left, w->title, strlen(w->title))) snprintf(line, sizeof(line), "%s", left);
        else if (left && left[0]) snprintf(line, sizeof(line), "%s %s", w->title, left);
        else snprintf(line, sizeof(line), "%s", w->title);
        memcpy(w->label, line, sizeof(line));
    } else {
        dk_compat_draw_snapshot(sf, w, c, cclip);
    }
    /* the status bar last: it shows what the app said in this very frame */
    draw_status(sf, w, front, clip, tui_rect_make(o.x + 1, sy, o.w - 2, 1), c);
}

/* --------------------------------------------------------------- taskbar -- */

/* One row of keys under the bar's raised top line, as the Windows 95 bar
   reads: every key solid face out to its side lines, raised or pressed;
   the tray the one sunken panel, its pieces clickable. Every colour here
   says something: an app's hue, a lamp's state, a latency band; nothing
   moves unless the state behind it did. */

#define TB_START_W 11                 /* |/| Start .| with a cell kept for the press */

/* A hue for text on the bar's face: bright on Bay 95's black, plain on
   Classic 95's silver (bright yellow and cyan vanish on silver). */
static uint8_t hue_fg(uint8_t hue, bool on_select)
{
    uint8_t c = hue & 7;
    if (on_select) return c == TUI_BLUE ? (TUI_CYAN | TUI_BRIGHT) : (uint8_t)(c | TUI_BRIGHT);
    if (!dk_light_face()) return c == TUI_WHITE ? (TUI_WHITE | TUI_BRIGHT) : (uint8_t)(c | TUI_BRIGHT);
    if (c == TUI_YELLOW) return TUI_RED;            /* readable on silver */
    if (c == TUI_CYAN) return TUI_BLUE;
    if (c == TUI_WHITE) return TUI_BLACK;
    return c;
}

static uint8_t on(uint8_t attr, uint8_t fg) { return (uint8_t)((attr & 0xF0) | (fg & 0x0F)); }

/* A taskbar key on the bar's row: solid face out to its side lines, which
   sit on the outer edges of its end cells. Raised: left HILITE, right
   SHADOW; pressed: the reverse. The bar's raised top line runs along the
   bottom of the row above, so the keys sit right under it with no gap. */
static void key_sides(tui_surface *sf, int x, int w, bool pressed)
{
    const tui_rect all = tui_surface_rect(sf);
    const int y = s_rows - 1;
    dk_edge_put(sf, all, x, y, LS_EDGE_L, pressed ? R_SHADOW : R_HILITE);
    dk_edge_put(sf, all, x + w - 1, y, LS_EDGE_R, pressed ? R_HILITE : R_SHADOW);
}

/* What the tray's pieces are, for clicks. */
enum { TR_NONE, TR_LINK, TR_SPK, TR_GPS, TR_RX, TR_MESH, TR_BT, TR_CLOCK };

typedef struct { char text[24]; uint8_t attr; int8_t spark; uint8_t item; } seg_t;

EXT_RAM_BSS_ATTR static struct { int x0, x1; uint8_t item; } s_tray_hits[12];
static int s_tray_hits_n;

/* The tray's contents, as coloured runs; `│` runs split it into groups. */
static int tray_build(seg_t *s, int cap_n)
{
    int n = 0;
    uint8_t item = TR_NONE;
    #define SEG(a, ...) do { if (n < cap_n) { snprintf(s[n].text, sizeof(s[n].text), __VA_ARGS__); \
                             s[n].attr = (a); s[n].spark = 0; s[n].item = item; n++; } } while (0)
    const uint8_t sh = dk_attr(R_SHADOW), tx = dk_attr(R_FACE);
    const int g0 = n;
    item = TR_LINK;
    if (s_lat_n > 1) {
        SEG(tx, " %*s", (s_lat_n + 1) / 2, "");      /* the sparkline goes over these */
        s[n - 1].spark = 1;
    }
    if (s_lat_last >= 0)
        SEG(s_lat_last < 60 ? dk_attr(R_GOOD) : s_lat_last < 150 ? dk_attr(R_WARN) : dk_attr(R_BAD), " %dms", s_lat_last);
    if (ls_rterm_status) {
        ls_rterm_status_t rs;
        ls_rterm_status(&rs);
        const int viewers = (rs.serial_on ? 1 : 0) + (rs.web_client ? 1 : 0) + (rs.client && rs.authed ? 1 : 0) +
                            (rs.ssh_client && rs.ssh_authed ? 1 : 0);
        const char *kind = rs.serial_on ? "USB" : rs.web_client ? "WEB" : rs.client ? "TCP" : rs.ssh_client ? "SSH" : NULL;
        if (kind) SEG(dk_attr(R_INFO), viewers > 1 ? " %s+%d" : " %s", kind, viewers - 1);
    }
    item = TR_NONE;
    if (n > g0) SEG(sh, " \xe2\x94\x82");                         /* │ */
    /* The speaker: its cone, and waves while there is sound. */
    item = TR_SPK;
    const int vol = dk_sys_volume();
    if (vol >= 0) {
        const bool muted = dk_sys_muted();
        SEG(dk_attr(R_STRONG), " \xe2\x97\x80");                  /* ◀ */
        if (muted) SEG(dk_attr(R_BAD), "\xc3\x97");               /* × */
        else SEG(vol > 0 ? dk_attr(R_INFO) : dk_attr(R_FACE), "%s", vol > 66 ? ")))" : vol > 33 ? "))" : vol > 0 ? ")" : "");
    }
    /* Lamps: the dot in the state's colour, the word in the face's. */
    if (ls_gps_get) {
        ls_gps_get(&s_gps);
        if (s_gps.alive) {
            item = TR_GPS;
            SEG(s_gps.fix ? dk_attr(R_GOOD) : dk_attr(R_WARN), " \xe2\x80\xa2");
            SEG(tx, "GPS");
            if (s_gps.fix) SEG(dk_attr(R_STRONG), " %s", s_gps.sats_used >= 4 ? "3D" : "2D");
            else SEG(dk_attr(R_WARN), " --");
        }
    }
    const char *claimed = ls_tui_radio_claimed();
    if (claimed) s_last_radio = claimed;
    if (claimed || s_last_radio) {
        item = TR_RX;
        SEG(claimed ? dk_attr(R_GOOD) : dk_attr(R_SHADOW), " \xe2\x80\xa2");
        SEG(tx, "%s", claimed ? claimed : "RX");
        if (!claimed) SEG(dk_attr(R_WARN), " parked");
    }
    item = TR_MESH;
    const int unread = ls_notify_unread ? ls_notify_unread() : 0;
    SEG(unread > 0 ? dk_attr(R_MESH) : dk_attr(R_SHADOW), " \xe2\x80\xa2");
    SEG(tx, unread > 0 ? "MESH " : "MESH");
    if (unread > 0) SEG(dk_attr(R_STRONG), "%d", unread > 99 ? 99 : unread);
    int bt_up = 0;
    const int bt = dk_sys_bt(&bt_up);
    if (bt >= 0) {
        item = TR_BT;
        SEG(bt_up ? dk_attr(R_INFO) : bt ? dk_attr(R_WARN) : dk_attr(R_SHADOW), " \xe2\x80\xa2");
        SEG(tx, "KBD");
        if (dk_bt_off()) SEG(dk_attr(R_WARN), " off");
    }
    item = TR_NONE;
    SEG(sh, " \xe2\x94\x82");
    item = TR_CLOCK;
    const char *clock = ls_tui_status_clock();
    SEG(dk_attr(R_STRONG), " %s ", clock && clock[0] ? clock : "--:--");
    #undef SEG
    return n;
}

/* Taskbar buttons, left to right, in the order the windows opened. */
static int task_order(int *ids)
{
    int n = 0;
    for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used) ids[n++] = i;
    for (int a = 1; a < n; a++)
        for (int b = a; b > 0 && s_w[ids[b]].id < s_w[ids[b - 1]].id; b--) {
            const int t = ids[b]; ids[b] = ids[b - 1]; ids[b - 1] = t;
        }
    for (int i = 0; i < n; i++) ids[i] = s_w[ids[i]].id;
    return n;
}

static int s_tray_x;

/* Buttons from x0, each bw wide with a one-cell gap. Wider on a big grid. */
static void task_geometry(int *x0, int *bw, int *n, int *ids)
{
    *n = task_order(ids);
    *x0 = TB_START_W + 1;
    const int free = s_tray_x - 1 - *x0;
    const int most = s_cols >= 300 ? 30 : s_cols >= 200 ? 24 : 20;
    *bw = *n ? free / *n - 1 : 0;
    if (*bw > most) *bw = most;
}

static int task_hit(int col)
{
    int ids[DK_WIN_SLOTS], n, x0, bw;
    task_geometry(&x0, &bw, &n, ids);
    if (bw < 6 || col < x0) return -1;
    const int i = (col - x0) / (bw + 1);
    return i < n && (col - x0) % (bw + 1) != bw ? ids[i] : -1;
}

static int tray_hit(int col)
{
    for (int i = 0; i < s_tray_hits_n; i++)
        if (col >= s_tray_hits[i].x0 && col < s_tray_hits[i].x1) return s_tray_hits[i].item;
    return TR_NONE;
}

static int tray_item_x(int item)
{
    for (int i = 0; i < s_tray_hits_n; i++) if (s_tray_hits[i].item == item) return s_tray_hits[i].x0;
    return s_tray_x;
}

static const char *name_of(const dk_win_t *w) { return w->app && w->app->name ? w->app->name : w->title; }

static bool hovering(int x, int w)
{
    return s_ptr_row == s_rows - 1 && s_ptr_col >= x && s_ptr_col < x + w && s_drag == DRAG_NONE;
}

static void draw_start(tui_surface *sf)
{
    const tui_rect all = tui_surface_rect(sf);
    const int y = s_rows - 1;
    const bool down = s_pressed_start || (dk_menu_depth() && dk_menu_at(0)->id == M_START);
    const bool hover = !down && hovering(0, TB_START_W);
    const uint8_t face = down ? dk_attr(R_SELECT) : hover ? dk_attr(R_TASKHOVER) : dk_attr(R_TASKKEY);
    dk_fill(sf, tui_rect_make(0, y - (s_touch_layout ? 1 : 0), TB_START_W, s_touch_layout ? 2 : 1), face);
    key_sides(sf, 0, TB_START_W, down);
    /* The fin, and the word with its accelerator; a pressed key's label
       moves one cell right, into the spare cell kept for it. */
    const int x = 1 + (down ? 1 : 0);
    const bool silver = dk_light_face() && !down;
    ls_box_put(sf, all, x, y, LS_BOX_DIAG_R, on(face, silver ? TUI_BLUE : (TUI_CYAN | TUI_BRIGHT)));
    ls_box_put(sf, all, x + 1, y, LS_BOX_V, on(face, silver ? TUI_BLUE : (TUI_CYAN | TUI_BRIGHT)));
    const uint8_t word = on(face, down ? (TUI_WHITE | TUI_BRIGHT) : dk_attr(R_TASKKEY));
    dk_text_accel(sf, all, x + 3, y, "Start", word,
                  on(face, down ? (TUI_YELLOW | TUI_BRIGHT) : silver ? TUI_RED : (TUI_YELLOW | TUI_BRIGHT)));
    const int k = dk_anim_start_progress();
    if (k < 1000) {
        /* a glint runs along the word and off the fin as the key goes down */
        static const char W[] = "Start";
        const int at = k * 7 / 1000 - 1;
        if (at >= 0 && at < 5) tui_put_char(sf, all, x + 3 + at, y, W[at], on(face, TUI_YELLOW | TUI_BRIGHT));
        if (at == -1 || at == 0) ls_box_put(sf, all, x, y, LS_BOX_DIAG_R, on(face, TUI_WHITE | TUI_BRIGHT));
    }
}

/* One window's button: its hue as a tag, the app's live line coloured.
   Front: pressed on the selection colour. On screen behind: a raised key.
   Minimized: flat on the bar, with a hollow tag. */
static void draw_button(tui_surface *sf, dk_win_t *w, int x, int bw, bool front)
{
    const int y = s_rows - 1;
    const bool min = w->state == LS_DESK_WIN_MIN;
    const bool hover = !front && hovering(x, bw);
    const uint8_t face = front ? dk_attr(R_SELECT) : hover ? dk_attr(R_TASKHOVER)
                       : min ? dk_attr(R_FACE) : dk_attr(R_TASKKEY);
    dk_fill(sf, tui_rect_make(x, y - (s_touch_layout ? 1 : 0), bw, s_touch_layout ? 2 : 1), face);
    key_sides(sf, x, bw, front);
    const tui_rect inner = tui_rect_make(x + 1, y, bw - 2, 1);
    int cx = x + 1 + (front ? 1 : 0);
    const bool on_sel = front || hover;
    if (w->kind == DK_APP && w->app)
        ls_box_put(sf, inner, cx, y, min ? LS_SHAPE_SQUARE : LS_SHAPE_DOT, on(face, hue_fg(w->app->hue, on_sel)));
    else
        ls_box_put(sf, inner, cx, y, LS_SHAPE_SQUARE, on(face, on_sel ? (TUI_YELLOW | TUI_BRIGHT) : hue_fg(TUI_YELLOW, false)));
    cx += 2;
    /* The name strong (plain when minimized), the live part in the app's
       hue: the app's own state, else what its screen put on the status row. */
    const size_t nl = strlen(w->title);
    char live[20];
    const char *lv = w->app ? dk_live_line(w->app, live, sizeof(live)) : NULL;
    if (!lv && !strncmp(w->label, w->title, nl) && w->label[nl] == ' ') {
        snprintf(live, sizeof(live), "%s", w->label + nl + 1);
        lv = live;
    }
    if (lv) {
        char line[sizeof(w->label)];
        snprintf(line, sizeof(line), "%s %s", name_of(w), lv);
        memcpy(w->label, line, sizeof(line));
    }
    const uint8_t name_at = on_sel ? on(face, TUI_WHITE | TUI_BRIGHT) : min ? face : on(face, dk_attr(R_TASKKEY));
    char name[sizeof(w->title)];
    snprintf(name, sizeof(name), "%s", w->title);
    cx += dk_text(sf, inner, cx, y, name, name_at);
    if (lv) {
        const uint8_t hue = w->app ? hue_fg(w->app->hue, on_sel) : dk_hue(TUI_CYAN);
        dk_text(sf, inner, cx + 1, y, lv, on(face, front ? (TUI_YELLOW | TUI_BRIGHT) : hue));
    }
}

static void draw_tray(tui_surface *sf)
{
    const tui_rect all = tui_surface_rect(sf);
    const int y = s_rows - 1;
    /* The tray's words come from a dozen calls and as many snprintfs: built
       five times a second (and at once when the colours change), drawn from
       what was built in between. */
    static seg_t seg[24];
    static int ns;
    static int64_t built_us = -1;
    static uint32_t built_sig;
    uint32_t sig = dk_prefs()->scheme + 1u;
    for (int r = 0; r < R_COUNT; r++) sig = sig * 31 + dk_attr(r);
    const int64_t now_us = esp_timer_get_time();
    if (built_us < 0 || sig != built_sig || now_us - built_us >= 200000 || now_us < built_us) {
        ns = tray_build(seg, 24);
        built_us = now_us;
        built_sig = sig;
    }
    int tw = 0;
    for (int i = 0; i < ns; i++) tw += dk_text_len(seg[i].text);
    const int w = tw + 2;                                   /* its two sides */
    s_tray_x = s_cols - w;
    /* Sunken: solid out to its sides, left SHADOW, right HILITE. */
    dk_fill(sf, tui_rect_make(s_tray_x, y - (s_touch_layout ? 1 : 0), w, s_touch_layout ? 2 : 1), dk_attr(R_TRAY));
    dk_edge_put(sf, all, s_tray_x, y, LS_EDGE_L, R_SHADOW);
    dk_edge_put(sf, all, s_cols - 1, y, LS_EDGE_R, R_HILITE);
    int tx = s_tray_x + 1;
    s_tray_hits_n = 0;
    for (int i = 0; i < ns; i++) {
        const int at = tx;
        tx += dk_text(sf, all, tx, y, seg[i].text, on(dk_attr(R_TRAY), seg[i].attr));
        if (seg[i].item) {
            if (s_tray_hits_n && s_tray_hits[s_tray_hits_n - 1].item == seg[i].item)
                s_tray_hits[s_tray_hits_n - 1].x1 = tx;
            else if (s_tray_hits_n < (int)(sizeof(s_tray_hits) / sizeof(s_tray_hits[0])))
                s_tray_hits[s_tray_hits_n++] = (typeof(s_tray_hits[0])){at, tx, seg[i].item};
        }
        if (seg[i].spark) {
            /* Two samples a cell, each cell coloured by the worse of its pair. */
            int mx = 1;
            for (int k = 0; k < s_lat_n; k++) if (s_lat[k] > mx) mx = s_lat[k];
            for (int k = 0; k < s_lat_n; k += 2) {
                const int worst = k + 1 < s_lat_n && s_lat[k + 1] > s_lat[k] ? s_lat[k + 1] : s_lat[k];
                const uint8_t a = worst < 60 ? dk_attr(R_GOOD) : worst < 150 ? dk_attr(R_WARN) : dk_attr(R_BAD);
                dk_spark(sf, all, at + 1 + k / 2, y, s_lat + k, k + 1 < s_lat_n ? 2 : 1, mx, on(dk_attr(R_TRAY), a));
            }
        }
    }
}

static void draw_taskbar(tui_surface *sf)
{
    const int y = s_rows - 1, top = s_rows - 2;
    const tui_rect all = tui_surface_rect(sf);
    dk_fill(sf, tui_rect_make(0, y, s_cols, 1), dk_attr(R_FACE));
    /* The bar's raised top line, on the bottom edge of the row above (the
       desktop's, wallpaper and all), so the bar starts at the line. */
    for (int x = 0; x < s_cols; x++) dk_edge_put(sf, all, x, top, LS_EDGE_B, R_HILITE);
    dk_wall_glass(sf, tui_rect_make(0, top, s_cols, 1));
    draw_tray(sf);
    draw_start(sf);
    int ids[DK_WIN_SLOTS], n, x0, bw;
    task_geometry(&x0, &bw, &n, ids);
    const dk_win_t *front = dk_front_win();
    for (int i = 0; i < n && bw >= 6; i++) {
        dk_win_t *w = dk_win(ids[i]);
        if (w) draw_button(sf, w, x0 + i * (bw + 1), bw, w == front);
    }
}

/* ---------------------------------------------------------------- draw -- */

static void relayout(int cols, int rows)
{
    s_cols = cols;
    s_rows = rows;
    for (int i = 0; i < DK_WIN_SLOTS; i++) {
        dk_win_t *w = &s_w[i];
        if (!w->used) continue;
        clamp(w);
        tui_rect c;
        dk_win_rects(w, NULL, &c);
        if (w->snap && (w->sw != c.w || w->sh != c.h)) dk_compat_forget(w);   /* a frame of another size is dropped */
    }
}

static void poll_finger(void);
static void dimmed(tui_surface *sf);
static void draw_tip(tui_surface *sf);
static void viewer_watch(void);

static void apply_console(void);
/* 'desk cost': where a desk frame's time goes, per stage, averaged (1/8) and
   the worst since the last read. */
enum { DC_DESKTOP, DC_BACK, DC_FRONT, DC_AFTER, DC_TASKBAR, DC_REST, DC_N };
static const char *const DC_NAME[DC_N] = { "wallpaper+icons", "back windows", "front window",
                                           "wall after", "taskbar", "menus+tips" };
static uint32_t s_dc_avg[DC_N], s_dc_max[DC_N];
static uint64_t s_dc_sum[DC_N];
static uint32_t s_dc_frames;
/* The stages are timed on the wall clock: the simulator's esp_timer is a
   script's clock and stands still inside a frame. */
#ifdef ESP_PLATFORM
static int64_t dc_now(void) { return esp_timer_get_time(); }
#else
#include <time.h>
static int64_t dc_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
#endif
static void dc_add(int k, int64_t us)
{
    const uint32_t u = (uint32_t)(us > 0 ? us : 0);
    s_dc_sum[k] += u;
    s_dc_avg[k] = s_dc_avg[k] ? (s_dc_avg[k] * 7 + u) / 8 : u;
    if (u > s_dc_max[k]) s_dc_max[k] = u;
}

/* A window with another one over all of it (a maximized one over everything)
   shows no cell: its draw is skipped. Not while a window zooms open or shut,
   when the trails show what is behind. */
static bool covered(int zi)
{
    const dk_win_t *w = dk_win(s_z[zi]);
    if (!w || dk_anim_active()) return false;
    const tui_rect work = dk_work();
    tui_rect o;
    dk_win_rects(w, &o, NULL);
    o = tui_rect_intersect(o, work);
    for (int j = zi + 1; j < s_nz; j++) {
        const dk_win_t *u = dk_win(s_z[j]);
        if (!u || u->state == LS_DESK_WIN_MIN) continue;
        tui_rect ou;
        dk_win_rects(u, &ou, NULL);
        ou = tui_rect_intersect(ou, work);
        if (ou.x <= o.x && ou.y <= o.y && ou.x + ou.w >= o.x + o.w && ou.y + ou.h >= o.y + o.h) return true;
    }
    return false;
}

static void draw_pairing(tui_surface *sf, uint32_t passkey)
{
    const tui_rect screen = tui_surface_rect(sf);
    const int width = sf->w < 46 ? sf->w : 46;
    const tui_rect box = tui_rect_make((sf->w - width) / 2, (sf->h - 20) / 2, width, 20);
    char code[7];
    snprintf(code, sizeof(code), "%06u", (unsigned)passkey);

    tui_frame_begin(sf);
    tui_fill(sf, screen, ' ', TUI_DEFAULT_ATTR);
    ls_panel_box(sf, box, "BLUETOOTH KEYBOARD", TUI_CYAN);
    tui_put_str(sf, box, box.x + (box.w - 19) / 2, box.y + 2,
                ".-[::]::::[::]:::-.", dk_attr(R_MESH));
    const tui_rect glass = ls_dui_glass(sf, tui_rect_make(box.x + 2, box.y + 4, box.w - 4, 7));
    const int digit_width = glass.w >= 37 ? 5 : 4;
    const int start = glass.x + (glass.w - (6 * digit_width + 7)) / 2;
    const uint8_t lit = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    for (int i = 0; i < 6; i++)
        ls_dui_seg(sf, glass, start + i * (digit_width + 1) + (i >= 3 ? 2 : 0),
                   glass.y, digit_width, 5, code[i], lit, 0);
    tui_put_str(sf, box, box.x + (box.w - 25) / 2, box.y + 12,
                "Type this on the keyboard", TUI_DEFAULT_ATTR);
    tui_put_str(sf, box, box.x + (box.w - 16) / 2, box.y + 13,
                "then press Enter", TUI_DEFAULT_ATTR);
    s_pairing_cancel = tui_rect_make(box.x + 2, box.y + 15, box.w - 4, 4);
    const ls_btn_t cancel = {.label = "CANCEL [C]"};
    const uint8_t hue = TUI_CYAN;
    const bool compact = ls_tui_compact();
    ls_tui_set_compact(false);
    ls_btn_bar_grid_slot(sf, s_pairing_cancel, &cancel, 1, 0, LS_BTN_SLOT_SCREEN, 1, &hue);
    ls_tui_set_compact(compact);
}

void ls_desk_draw(tui_surface *sf)
{
    if (!sf) return;
    ls_tui_pointer_overlay(-1, -1);
    apply_console();
    dk_keyboard_poll(s_on && !ls_tui_locked());
    if (!s_on || ls_tui_locked()) { ls_tui_router_draw(sf); return; }
    uint32_t passkey;
    const uint32_t pairing = hid_pairing_passkey ? hid_pairing_passkey(&passkey) : 0;
    if (pairing) {
        if (s_pairing_op != pairing) {
            cancel_client_finger();
            s_drag = DRAG_NONE;
        }
        s_pairing_op = pairing;
        draw_pairing(sf, passkey);
        return;
    }
    s_pairing_op = 0;
    {   /* a switch an app asked for (STORE's card): here it is that app's window */
        const int later = ls_tui_screen_take_later();
        for (int i = 0; later >= 0 && i < ls_app_count(); i++) {
            const ls_app_t *a = ls_app_at(i);
            if (a && a->screen && ls_tui_screen_index_of(a->screen) == later) { ls_desk_open_app(a->id); break; }
        }
    }
    if (s_res_pending) {
        /* the desk came on: the resolution the owner chose, once */
        int c, r;
        s_res_pending = false;
        if (ls_desk_res_get(&c, &r) && (c != sf->w || r != sf->h) && ls_rterm_request_grid) ls_rterm_request_grid(c, r);
    }
    if (sf->w != s_cols || sf->h != s_rows) relayout(sf->w, sf->h);
    if (s_pointer_until && esp_timer_get_time() >= s_pointer_until && s_drag == DRAG_NONE) {
        s_pointer_until = 0;
        s_ptr_col = s_ptr_row = s_icon_hover = -1;
        s_hover_win = -1;
    }
    palette_follow();
    dk_roles_sync();
    poll_finger();
    dk_store_tick();

    /* A card app that quit itself (its own Exit) closes its window. */
    {
        dk_win_t *f = dk_front_win();
        if (f && dk_compat_quit(f)) ls_desk_close(f->id);
    }
    /* The window that just left the front keeps its last frame. */
    dk_win_t *front = dk_front_win();
    const int fid = front ? front->id : -1;
    if (fid != s_last_front) {
        dk_win_t *old = dk_win(s_last_front);
        if (old && old->kind == DK_APP && dk_compat_live_id() == old->id) dk_compat_snapshot(old);
        s_last_front = fid;
    }
    /* Latency: a sample a second, only when there is one. */
    int p50 = 0, p95 = 0;
    const int64_t now = esp_timer_get_time();
    if (now - s_lat_us >= 1000000 && ls_input_latency(&p50, &p95)) {
        s_lat_us = now;
        if (s_lat_n == 16) { memmove(s_lat, s_lat + 1, sizeof(s_lat) - sizeof(s_lat[0])); s_lat_n--; }
        s_lat[s_lat_n++] = p50;
        s_lat_last = p50;
    }

    const bool small = small_desk(sf->w, sf->h);
    if ((s_full || small) && front && front->kind == DK_APP) {
        /* The app gets every cell, as it would without the desk. */
        dk_compat_select(front);
        ls_tui_screen_set_full(true);
        full_palette(true);
        dk_compat_full_inks(true);            /* its selection, keys and captions in the scheme's colours here too */
        ls_tui_router_draw(sf);
        dk_compat_full_inks(false);
        if (s_focus && esp_timer_get_time() < s_focus_banner_us) {
            /* Two seconds to say where the desk went, then the app has the row back. */
            char msg[96];
            snprintf(msg, sizeof(msg), " FOCUSED: %s at full rate   F11 returns to the desk ",
                     front->app && front->app->name ? front->app->name : "app");
            const int n = dk_text_len(msg);
            dk_text(sf, tui_surface_rect(sf), (sf->w - n) / 2 > 0 ? (sf->w - n) / 2 : 0, 0, msg, dk_attr(R_TIP));
        }
        if (small) {
            const char *msg = " The PC window is too small for the desktop (100x30). ";
            dk_text(sf, tui_surface_rect(sf), 0, sf->h - 1, msg, dk_attr(R_TIP));
        }
        return;
    }
    s_full = false;
    s_focus = false;
    full_palette(false);
    tui_frame_begin(sf);
    s_dc_frames++;
    int64_t t0 = dc_now(), t1;
    draw_desktop(sf);
    dk_gadgets_draw(sf, dk_work());
    if (s_drag == DRAG_BAND && s_drag_moved) dk_frame_march(sf, dk_work(), band_rect(), dk_attr(R_DESK_TEXT), s_outline_step);
    t1 = dc_now(); dc_add(DC_DESKTOP, t1 - t0); t0 = t1;
    int64_t front_us = 0;
    for (int i = 0; i < s_nz; i++) {
        dk_win_t *w = dk_win(s_z[i]);
        if (!w || w->state == LS_DESK_WIN_MIN || covered(i)) continue;
        const int64_t ws = dc_now();
        draw_window(sf, w, w == front);
        if (w == front) front_us = dc_now() - ws;
    }
    t1 = dc_now(); dc_add(DC_BACK, t1 - t0 - front_us); dc_add(DC_FRONT, front_us); t0 = t1;
    tui_rect keep = tui_rect_make(0, 0, 0, 0);
    if (front && (front->kind == DK_APP || front->shell == DK_SHELL_PHONE)) dk_win_rects(front, NULL, &keep);
    dk_wall_after_windows(sf, tui_rect_make(0, 0, s_cols, s_rows - 1), keep);
    t1 = dc_now(); dc_add(DC_AFTER, t1 - t0); t0 = t1;
    if (s_drag == DRAG_MOVE && s_drag_moved && !dk_prefs()->live_drag)
        dk_frame_march(sf, dk_work(), s_outline, dk_attr(R_STRONG), s_outline_step);
    if (s_kbd_mode && dk_win(s_kbd_win)) {
        /* a window in hand: its outline marches as the arrows step it */
        tui_rect o;
        dk_win_rects(dk_win(s_kbd_win), &o, NULL);
        dk_frame_march(sf, dk_work(), o, dk_attr(R_STRONG), s_outline_step);
        const char *how = s_kbd_mode == 1 ? " Arrows move it   Enter keeps   Esc puts it back "
                                          : " Arrows step Small, Medium, Large   Enter keeps   Esc puts it back ";
        dk_text(sf, dk_work(), o.x + 2, o.y + 1, how, dk_attr(R_TIP));
    }
    char carried[40];
    if (s_drag == DRAG_CLIENT && s_drag_moved && dk_win(s_drag_win) && dk_win(s_drag_win)->shell == DK_SHELL_FOLDER &&
        dk_win(s_drag_win)->kind == DK_SHELL && dk_folder_drag_item(carried, sizeof(carried))) {
        /* a row carried out of the folder window: where its icon will land */
        const tui_rect g = tui_rect_make(s_ptr_col - DK_ICON_W / 2, s_ptr_row - DK_ICON_H / 2, DK_ICON_W, DK_ICON_H);
        dk_frame_dashed(sf, dk_work(), g, dk_attr(R_STRONG));
        dk_text(sf, tui_rect_intersect(dk_work(), dk_inner(g)), g.x + 1, g.y + DK_ICON_H - 2, carried, dk_attr(R_TIP));
    }
    draw_taskbar(sf);
    t1 = dc_now(); dc_add(DC_TASKBAR, t1 - t0); t0 = t1;
    dk_anim_draw_trails(sf);
    dimmed(sf);
    dk_menu_draw(sf);
    draw_switcher(sf);
    if (!s_touch_layout) draw_tip(sf);
    viewer_watch();
    if (dk_anim_splash_on()) dk_anim_draw(sf);
    else if (s_touch_layout && (s_pointer_until > now || (s_pointer_until && s_drag != DRAG_NONE)))
        ls_tui_pointer_overlay(s_ptr_col, s_ptr_row);
    dc_add(DC_REST, dc_now() - t0);
    if (ls_lap_mic_active && ls_lap_mic_active()) tui_put_str(sf,tui_surface_rect(sf),sf->w>7?sf->w-7:0,0," MIC ON",TUI_ATTR(TUI_WHITE,TUI_RED));
}

/* The taskbar button of a window, for the zoom trails. */
static tui_rect task_rect(int id)
{
    int ids[DK_WIN_SLOTS], n, x0, bw;
    task_geometry(&x0, &bw, &n, ids);
    for (int i = 0; i < n; i++)
        if (ids[i] == id && bw >= 6) return tui_rect_make(x0 + i * (bw + 1), s_rows - 1, bw, 1);
    return tui_rect_make(0, s_rows - 1, TB_START_W, 1);
}

/* The Shut Down dialog's dimmed desktop: everything else in the shadow
   colours with a halftone over its empty cells, swept in from the top left
   as the dialog opens. */
static void dimmed(tui_surface *sf)
{
    const dk_win_t *sd = dk_win_shell(DK_SHELL_SHUTDOWN);
    if (!sd) return;
    tui_rect keep;
    dk_win_rects(sd, &keep, NULL);
    const int k = dk_anim_dim_progress();
    const int reach = (sf->w + sf->h) * k / 1000;
    for (int y = 0; y < sf->h; y++)
        for (int x = 0; x < sf->w; x++) {
            if (tui_rect_contains(keep, x, y) || x + y > reach) continue;
            tui_cell *c = &sf->back[(size_t)y * sf->w + x];
            if (c->ch < 0x100 && (uint8_t)c->ch == (uint8_t)LS_TUI_IMAGE_CELL) c->ch = ' ';
            if (c->ch == ' ' || c->ch == 0) {
                c->ch = (int16_t)(((x + y) & 1) ? 0x2855 : 0x28AA);
                c->attr = TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK);
            } else {
                c->attr = TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK);
            }
        }
}

/* Tooltips: half a second still over a key, its words typed in a letter
   at a time; the next move takes it away. */
static int s_tip_col = -1, s_tip_row = -1;
static int64_t s_tip_us;
static void hover_at(int col, int row)
{
    if (col != s_tip_col || row != s_tip_row) { s_tip_col = col; s_tip_row = row; s_tip_us = esp_timer_get_time(); }
    /* the title key under the pointer */
    int win = -1, key = 0;
    const dk_win_t *f = dk_front_win();
    if (f) {
        tui_rect o;
        dk_win_rects(f, &o, NULL);
        if (row >= o.y && row < o.y + title_height()) {
            key = title_key_at(f, o, col);
            if (key) win = f->id;
        }
    }
    if (win != s_hover_win || key != s_hover_key) { s_hover_win = win; s_hover_key = key; s_hover_us = esp_timer_get_time(); }
}

static dk_win_t *win_at(int col, int row);
static bool tip_text(int col, int row, char *buf, size_t n)
{
    if (row < s_rows - 1 && s_icon_hover >= 0 && !win_at(col, row)) {
        /* an icon: its whole name, and what it opens */
        const dk_icon_t *it = dk_items_at(s_icon_hover);
        char what[40];
        dk_items_what(it, what, sizeof(what));
        return it && snprintf(buf, n, "%s - %s", dk_items_label(it), what) > 0;
    }
    if (s_hover_win >= 0 && s_hover_key == KEY_SIZE) {
        const dk_win_t *w = dk_win(s_hover_win);
        return w && snprintf(buf, n, "Size: %s - click for the sizes",
                             dk_size_name(w->state == LS_DESK_WIN_MAX ? DK_SIZE_N : w->size)) > 0;
    }
    if (s_hover_win >= 0 && s_hover_key) {
        const dk_win_t *w = dk_win(s_hover_win);
        const bool max = w && w->state == LS_DESK_WIN_MAX;
        return snprintf(buf, n, "%s", s_hover_key == KEY_CLOSE ? "Close" : s_hover_key == KEY_MAX ? (max ? "Restore" : "Maximize")
                                                                                                   : "Minimize") > 0;
    }
    {
        const dk_win_t *f = dk_front_win();
        tui_rect o;
        if (f && (dk_win_rects(f, &o, NULL), on_grip(f, o, col, row)))
            return snprintf(buf, n, "Size: %s - click for %s", dk_size_name(f->size), dk_size_name(size_next(f))) > 0;
    }
    if (row != s_rows - 1) return false;
    if (col < TB_START_W) return snprintf(buf, n, "Click here to begin.") > 0;
    if (col >= s_tray_x) {
        switch (tray_hit(col)) {
        case TR_SPK: return snprintf(buf, n, dk_sys_muted() ? "Sound off" : "Volume %d%%", dk_sys_volume()) > 0;
        case TR_CLOCK: {
            const char *c = ls_tui_status_clock();
            return snprintf(buf, n, "%s %s - click for the date", c && c[0] ? c : "--:--", ls_tz_current_label()) > 0;
        }
        case TR_GPS: return snprintf(buf, n, s_gps.fix ? "GPS fix, %d satellites" : "GPS: no fix yet", s_gps.sats_used) > 0;
        case TR_RX: { const char *r = ls_tui_radio_claimed(); return snprintf(buf, n, r ? "Receiving: %s" : "Receiver parked", r) > 0; }
        case TR_MESH: return snprintf(buf, n, "Mesh chat") > 0;
        case TR_BT: return snprintf(buf, n, dk_bt_off() ? "Bluetooth is off: no keyboard connects" : "Bluetooth keyboards") > 0;
        case TR_LINK: return snprintf(buf, n, s_lat_last >= 0 ? "Round trip to the board: %d ms" : "The link to this viewer", s_lat_last) > 0;
        default: return false;
        }
    }
    const int id = task_hit(col);
    const dk_win_t *w = dk_win(id);
    return w && snprintf(buf, n, "%s", w->label) > 0;
}

static void draw_tip(tui_surface *sf)
{
    if (dk_menu_depth() || s_drag != DRAG_NONE || s_tip_col < 0) return;
    const int64_t held = esp_timer_get_time() - s_tip_us;
    if (held < 500000) return;
    char t[72];
    if (!tip_text(s_tip_col, s_tip_row, t, sizeof(t))) return;
    const int n = dk_text_len(t);
    const int shown = dk_prefs()->anim ? (int)((held - 500000) / 18000) : n;
    int x = s_tip_col, y = s_tip_row == s_rows - 1 ? s_rows - 2 : s_tip_row + 1;
    if (x + n + 2 > sf->w) x = sf->w - n - 2;
    if (x < 0) x = 0;
    char part[76];
    snprintf(part, sizeof(part), " %.*s", shown < n ? shown : n, t);
    const tui_rect r = tui_rect_make(x, y, (shown < n ? shown : n) + 2, 1);
    dk_fill(sf, r, dk_attr(R_TIP));
    dk_text(sf, r, x, y, part, dk_attr(R_TIP));
}

/* A viewer arriving gets the welcome. */
static int s_viewers = -1;
static void viewer_watch(void)
{
    if (!ls_rterm_status) return;
    ls_rterm_status_t rs;
    ls_rterm_status(&rs);
    const int v = (rs.serial_on ? 1 : 0) + (rs.web_client ? 1 : 0) + (rs.client && rs.authed ? 1 : 0) +
                  (rs.ssh_client && rs.ssh_authed ? 1 : 0);
    if (s_viewers >= 0 && v > s_viewers) dk_anim_splash();
    s_viewers = v;
}

/* --------------------------------------------------------------- input -- */

static dk_win_t *win_at(int col, int row)
{
    for (int i = s_nz - 1; i >= 0; i--) {
        dk_win_t *w = dk_win(s_z[i]);
        if (!w || w->state == LS_DESK_WIN_MIN) continue;
        tui_rect o;
        dk_win_rects(w, &o, NULL);
        if (tui_rect_contains(o, col, row)) return w;
    }
    return NULL;
}

static void context_menu_for(dk_win_t *w, int col, int row, bool title)
{
    cancel_client_finger();
    if (!w) { dk_menu_open(M_DESKTOP, 0, col, row); return; }
    dk_menu_open(title || w->kind != DK_APP ? M_WINDOW : M_APPCTX, w->id, col, row);
}

static void toggle_start(void)
{
    cancel_client_finger();
    if (dk_menu_depth() && dk_menu_at(0)->id == M_START) { dk_menu_close_all(); return; }
    dk_anim_start();
    dk_menu_open(M_START, 0, 0, s_rows - 2);
}

static bool desk_key(ls_tk_t k, char ch, uint8_t mods)
{
    const bool ctrl = mods & LS_IMOD_CTRL, alt = mods & LS_IMOD_ALT;
    if (k == LS_TK_META || k == LS_TK_MENU || (ctrl && k == LS_TK_ESC)) { toggle_start(); return true; }
    if (k == LS_TK_F10) {
        /* The menu bar of the window in front, as on Windows: its first menu
           comes down, Left and Right walk the bar, F10 or Esc puts it away.
           With no window (or the keys on the desktop) there is one menu: Start. */
        dk_win_t *f = dk_front_win();
        if (dk_menu_depth()) { dk_menu_close_all(); return true; }
        if (!f || s_desk_keys) { toggle_start(); return true; }
        if (has_bar(f)) bar_show(f, 0, true);
        else if (f->kind == DK_APP && f->own_bar) own_bar_show(f, 0, true);
        return true;                                     /* a dialog has no bar */
    }
    s_key_mods = mods;
    if (dk_menu_depth()) {
        /* A menu pulled from a window's bar: Left and Right walk the bar. */
        dk_win_t *f = dk_front_win();
        const int open = f && has_bar(f) ? bar_open(f) : -1;
        if (open >= 0 && dk_menu_depth() == 1 && (k == LS_TK_LEFT || k == LS_TK_RIGHT)) {
            const dk_menu_t *m = dk_menu_at(0);
            const bool sub = k == LS_TK_RIGHT && m->sel >= 0 && m->it[m->sel].kind == MI_SUB;
            if (!sub) { bar_show(f, (open + (k == LS_TK_RIGHT ? 1 : BAR_N - 1)) % BAR_N, true); return true; }
        }
        if (open >= 0 && alt && k == LS_TK_CHAR && bar_key(ch) >= 0) { bar_show(f, bar_key(ch), true); return true; }
        return dk_menu_key(k, ch);
    }
    if (s_kbd_mode) return kbd_drag_key(k);
    /* The switcher: Tab steps it while Ctrl or Alt is held; F6 steps and lets go. */
    if ((ctrl || alt) && k == LS_TK_TAB) { switch_step(mods & LS_IMOD_SHIFT ? -1 : 1, false); return true; }
    if (k == LS_TK_F6 || (ctrl && k == LS_TK_CHAR && ch == '`')) { switch_step(1, true); return true; }
    if (s_sw_on) {
        if (k == LS_TK_TAB || k == LS_TK_DOWN || k == LS_TK_RIGHT) { switch_step(1, s_sw_sticky); return true; }
        if (k == LS_TK_UP || k == LS_TK_LEFT) { switch_step(-1, s_sw_sticky); return true; }
        if (k == LS_TK_ALT || k == LS_TK_CTRL || k == LS_TK_SHIFT) return true;
        switch_commit(k != LS_TK_ESC);
        return true;
    }
    dk_win_t *front = dk_front_win();
    /* Help: on the desktop and in the desk's own windows. An app in front
       keeps its F1 (NOTES, CALLS and the tab keys use it). */
    if (k == LS_TK_F1 && (!front || s_desk_keys || front->kind == DK_SHELL)) { ls_desk_open_about(); return true; }
    /* Focused mode's banner says F11 returns to the desk, so F11 alone leaves it too. */
    if ((ctrl || s_focus) && k == LS_TK_F11) { ls_desk_focus(!s_focus); return true; }
    if (k == LS_TK_F11 || (alt && k == LS_TK_ENTER)) { ls_desk_fullscreen(!s_full); return true; }
    if (k == LS_TK_F9) { ls_desk_set_theme((ls_desk_theme() + 1) % LS_DESK_THEME_COUNT); return true; }
    if ((ctrl || alt) && k == LS_TK_F4) { if (front) ls_desk_close(front->id); return true; }
    if (alt && k == LS_TK_CHAR && front && !s_desk_keys) {
        if (ch == ' ') {                                 /* Alt+Space: the window's own menu */
            tui_rect o;
            dk_win_rects(front, &o, NULL);
            dk_menu_open_kbd(M_WINDOW, front->id, o.x, o.y + 1);
            return true;
        }
        if (has_bar(front) && bar_key(ch) >= 0) { bar_show(front, bar_key(ch), true); return true; }
        if (front->own_bar) {                            /* Alt+D, Alt+W, Alt+H: the desk's menus in the app's bar */
            const char u = (char)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
            const int i = u == 'D' ? 0 : u == 'W' ? 1 : u == 'H' ? 2 : -1;
            if (i >= 0 && own_bar_show(front, i, true)) return true;
        }
    }
    if (front && !s_desk_keys) {
        bool took = false;
        if (front->kind == DK_SHELL) took = dk_shell_key(front, k, ch);
        else took = dk_compat_key(k, ch);
        if (!took && k == LS_TK_ESC) {
            if (ls_tui_screen_cell_back()) { ls_desk_close(front->id); return true; }
            /* An Esc nobody wanted is the right button: the window's menu. */
            tui_rect c;
            dk_win_rects(front, NULL, &c);
            const bool inside = tui_rect_contains(c, s_ptr_col, s_ptr_row);
            context_menu_for(front, inside ? s_ptr_col : c.x + 1, inside ? s_ptr_row : c.y, false);
        }
        return true;
    }
    /* The desktop: arrows walk the icons, Enter opens, F2 renames, Delete
       sends to the bin; Tab hands the keys back to the window in front. */
    const int count = dk_items_count();
    const tui_rect work = dk_work();
    const int per_col = (work.h - 1) / 8 > 0 ? (work.h - 1) / 8 : 1;
    switch (k) {
    case LS_TK_DOWN:  s_icon_sel = s_icon_sel < 0 ? 0 : s_icon_sel + 1; break;
    case LS_TK_UP:    s_icon_sel = s_icon_sel <= 0 ? 0 : s_icon_sel - 1; break;
    case LS_TK_RIGHT: s_icon_sel = s_icon_sel < 0 ? 0 : s_icon_sel + per_col; break;
    case LS_TK_LEFT:  s_icon_sel = s_icon_sel < per_col ? 0 : s_icon_sel - per_col; break;
    case LS_TK_HOME:  s_icon_sel = 0; break;
    case LS_TK_END:   s_icon_sel = count - 1; break;
    case LS_TK_ENTER: {
        const uint32_t m = icon_mask();
        for (int i = 0; i < count; i++) if (m & icon_bit(i)) dk_items_open(i);
        return true;
    }
    case LS_TK_F2:    if (s_icon_sel >= 0) dk_do(A_ITEM_RENAME, s_icon_sel); return true;
    case LS_TK_DELETE: if (s_icon_sel >= 0) dk_do(A_ITEM_DELETE, s_icon_sel); return true;
    case LS_TK_ESC: {
        /* the selected icon's menu, or the desktop's */
        tui_rect r = tui_rect_make(s_ptr_col, s_ptr_row, 1, 1);
        if (s_icon_sel >= 0) { r = dk_items_rect(s_icon_sel); dk_menu_open(M_ICON, s_icon_sel, r.x + 4, r.y + 3); }
        else { s_ctx_col = s_ctx_row = -1; dk_menu_open(M_DESKTOP, 0, s_ptr_col, s_ptr_row); }
        return true;
    }
    case LS_TK_TAB:   if (s_nz) ls_desk_raise(s_z[s_nz - 1]); return true;
    case LS_TK_CHAR:
        if ((mods & LS_IMOD_CTRL) && (ch == 'a' || ch == 'A' || ch == 1)) {      /* Ctrl+A: every icon */
            if (count > 0) { s_icon_mask = count >= 32 ? 0xFFFFFFFFu : (1u << count) - 1; if (s_icon_sel < 0) s_icon_sel = 0; }
            return true;
        }
        /* a letter goes to the next icon whose name starts with it */
        for (int d = 1; d <= count; d++) {
            const int i = ((s_icon_sel < 0 ? -1 : s_icon_sel) + d) % count;
            const char *l = dk_items_label(dk_items_at(i));
            if (l[0] && (l[0] | 0x20) == (ch | 0x20)) { s_icon_sel = i; break; }
        }
        return true;
    default: return true;
    }
    if (s_icon_sel >= count) s_icon_sel = count - 1;
    s_icon_mask = 0;                                  /* an arrow or a letter: one icon again */
    return true;
}

/* The rubber band: from where the button went down to the pointer. */
static tui_rect band_rect(void)
{
    const int x0 = s_down_col < s_ptr_col ? s_down_col : s_ptr_col, x1 = s_down_col < s_ptr_col ? s_ptr_col : s_down_col;
    const int y0 = s_down_row < s_ptr_row ? s_down_row : s_ptr_row, y1 = s_down_row < s_ptr_row ? s_ptr_row : s_down_row;
    return tui_rect_make(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

static void title_press(dk_win_t *w, tui_rect o, int col, int row, bool dbl)
{
    int kmin, kmax, kclose;
    title_keys(w, o, &kmin, &kmax, &kclose);
    if (col >= o.x && col < o.x + title_key_width()) {
        if (dbl) ls_desk_close(w->id);
        else dk_menu_open(M_WINDOW, w->id, o.x, o.y + title_height());
        return;
    }
    const int key = title_key_at(w, o, col);
    if (key == KEY_SIZE) {
        /* the presets drop down from the size key, as a menu bar's would */
        const dk_menu_t *m0 = dk_menu_at(0);
        if (m0 && m0->id == M_WINSIZE && m0->arg == w->id) dk_menu_close_all();
        else dk_menu_open(M_WINSIZE, w->id, title_size_key(w, o), o.y + 1);
        return;
    }
    if (key) { s_drag = DRAG_KEY; s_drag_key = key; s_drag_win = w->id; return; }
    if (dbl) { ls_desk_maximize(w->id); return; }
    if (w->state == LS_DESK_WIN_MAX) return;
    s_drag = DRAG_MOVE;
    s_drag_win = w->id;
    s_drag_dx = col - o.x;
    s_drag_dy = row - o.y;
    s_outline = o;
}

/* The tray's pieces open their popups above themselves. */
static void tray_click(int item, int button)
{
    const int x = tray_item_x(item), y = s_rows;      /* clamped up onto the bar */
    switch (item) {
    case TR_SPK:   dk_menu_open(button == LS_IBTN_RIGHT ? M_SOUND : M_VOLUME, 0, x, y); break;
    case TR_CLOCK:
        if (button == LS_IBTN_RIGHT) dk_cpl_open(DK_CPL_DATE);
        else dk_menu_open(M_CLOCK, 0, x, y);
        break;
    case TR_LINK: if (button == LS_IBTN_RIGHT) dk_cpl_open(DK_CPL_NETWORK); break;
    case TR_RX:    dk_menu_open(M_RX, 0, x, y); break;
    case TR_MESH:  dk_menu_open(M_MESH, 0, x, y); break;
    case TR_BT:
        if (s_touch_layout && button == LS_IBTN_LEFT) dk_keyboard_open(true);
        else dk_menu_open(M_BT, 0, x, y);
        break;
    case TR_GPS:   dk_menu_open(M_GPS, 0, x, y); break;
    default: break;
    }
}

/* A tray popup by name, as its click opens it (tests, the console). */
bool ls_desk_tray_popup(const char *name, bool right)
{
    static const struct { const char *name; int item; } T[] = {
        {"volume", TR_SPK}, {"clock", TR_CLOCK}, {"radio", TR_RX}, {"mesh", TR_MESH},
        {"keyboard", TR_BT}, {"gps", TR_GPS},
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
        if (name && !strcmp(name, T[i].name)) {
            tray_click(T[i].item, right ? LS_IBTN_RIGHT : LS_IBTN_LEFT);
            return dk_menu_depth() > 0;
        }
    return false;
}

/* Hand the app in the front window the held finger, in its own coordinates:
   sliders, map pan and game sticks follow it. Only the live front app. */
static void client_finger(const ls_input_ev_t *ev, bool down)
{
    dk_win_t *w = dk_win(s_drag_win);
    if (!w || w->kind != DK_APP || w != dk_front_win()) return;
    if (s_full || small_desk(s_cols, s_rows)) {
        ls_tui_touch_client(ev->col, ev->row, ev->px, ev->py, down);
        return;
    }
    tui_rect c;
    dk_win_rects(w, NULL, &c);
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    dk_compat_finger(ev->col - c.x, ev->row - c.y, ev->px - c.x * cw, ev->py - c.y * ch, down);
}

static bool desk_pointer(const ls_input_ev_t *ev)
{
    const int col = ev->col, row = ev->row;
    s_ptr_col = col;
    s_ptr_row = row;
    const int bar = s_rows - 1;
    if (ev->kind == LS_IEV_PTR_MOVE) {
        s_icon_hover = s_drag == DRAG_NONE && !dk_menu_depth() && row < bar && !win_at(col, row) ? dk_items_hit(col, row) : -1;
        if (s_drag == DRAG_MOVE) {
            const tui_rect work = dk_work();
            int x = col - s_drag_dx, y = row - s_drag_dy;
            if (y < 0) y = 0;
            if (y > work.h - 1) y = work.h - 1;
            if (x < 1 && x > -2) x = 0;                               /* snap to the edges within a cell */
            if (x + s_outline.w > work.w - 1 && x + s_outline.w < work.w + 2) x = work.w - s_outline.w;
            /* all of it stays on the desktop: no window is left half off an edge */
            if (x + s_outline.w > work.w) x = work.w - s_outline.w;
            if (y + s_outline.h > work.h) y = work.h - s_outline.h;
            if (x < 0) x = 0;
            if (y < 0) y = 0;
            s_outline.x = x;
            s_outline.y = y;
            s_drag_moved = true;
            s_outline_step++;                              /* the outline marches as it moves */
            dk_win_t *w = dk_win(s_drag_win);
            if (w && dk_prefs()->live_drag) { w->x = x; w->y = y; clamp(w); }
        } else if (s_drag == DRAG_ICON && s_drag_icon >= 0) {
            const tui_rect work = dk_work();
            int x = col - s_drag_dx, y = row - s_drag_dy;
            if (x < 0) x = 0;
            if (y < 0) y = 0;
            if (x > work.w - 12) x = work.w - 12;
            if (y > work.h - 7) y = work.h - 7;
            if (s_drag_moved || col != s_down_col || row != s_down_row) {
                const uint32_t m = icon_mask();
                if (m != icon_bit(s_drag_icon) && (m & icon_bit(s_drag_icon))) {
                    /* the group moves as one, each icon kept on the desktop */
                    for (int i = 0; i < dk_items_count() && i < 32; i++) {
                        if (!(m & icon_bit(i))) continue;
                        int gx = col - s_grp_dx[i], gy = row - s_grp_dy[i];
                        gx = gx < 0 ? 0 : gx > work.w - 12 ? work.w - 12 : gx;
                        gy = gy < 0 ? 0 : gy > work.h - 7 ? work.h - 7 : gy;
                        dk_items_place(i, gx, gy);
                    }
                } else dk_items_place(s_drag_icon, x, y);
                s_drag_moved = true;
            }
        } else if (s_drag == DRAG_BAND) {
            if (col != s_down_col || row != s_down_row) s_drag_moved = true;
            if (s_drag_moved) {
                /* every icon the band touches, with what Ctrl kept from before */
                const tui_rect b = band_rect();
                uint32_t m = s_band_keep;
                int last = -1;
                for (int i = 0; i < dk_items_count() && i < 32; i++) {
                    const tui_rect r = dk_items_rect(i);
                    if (r.x < b.x + b.w && b.x < r.x + r.w && r.y < b.y + b.h && b.y < r.y + r.h) { m |= icon_bit(i); last = i; }
                }
                s_outline_step++;
                s_icon_mask = m;
                if (!(m & icon_bit(s_icon_sel))) s_icon_sel = last;
                if (s_icon_sel < 0 && m) for (int i = 0; i < 32; i++) if (m & icon_bit(i)) { s_icon_sel = i; break; }
                if (!m) s_icon_sel = -1;
            }
        } else if (s_drag == DRAG_CLIENT) {
            if (col != s_down_col || row != s_down_row) s_drag_moved = true;
            client_finger(ev, true);
        } else if (dk_menu_depth()) {
            dk_win_t *f = dk_front_win();
            if (f && has_bar(f) && bar_open(f) >= 0) {
                tui_rect c;
                dk_win_rects(f, NULL, &c);
                const int j = dk_menubar_hit(c.x, c.y - 1, BAR_NAMES, BAR_N, col, row);
                if (j >= 0 && j != bar_open(f)) { bar_show(f, j, false); return true; }
            } else if (f && f->own_bar && bar_open(f) >= 1) {
                tui_rect c;
                dk_win_rects(f, NULL, &c);
                const int j = dk_compat_shell_hit(f, col - c.x, row - c.y, NULL);
                if (j >= 0 && j != bar_open(f) - 1) { own_bar_show(f, j, false); return true; }
            }
            dk_menu_pointer(ev);
        }
        return true;
    }
    if (ev->kind == LS_IEV_WHEEL) {
        dk_win_t *f = dk_front_win();
        tui_rect c;
        if (f && f->kind == DK_APP && (dk_win_rects(f, NULL, &c), tui_rect_contains(c, col, row))) {
            ls_tui_pointer_set(col-c.x, row-c.y);
            for (int i=0, n=abs(ev->wheel); i<n; i++)
                dk_compat_key(ev->wheel > 0 ? LS_TK_WHEEL_DOWN : LS_TK_WHEEL_UP, 0);
            ls_tui_pointer_set(-1,-1);
        } else if (f && f->kind == DK_SHELL && !dk_menu_depth()) {
            for (int i = 0, n = abs(ev->wheel); i < n; i++)
                dk_shell_key(f, ev->wheel > 0 ? LS_TK_WHEEL_DOWN : LS_TK_WHEEL_UP, 0);
        }
        return true;
    }
    if (ev->kind == LS_IEV_PTR_UP) {
        if (ev->button != LS_IBTN_LEFT) return true;
        const int drag = s_drag;
        s_drag = DRAG_NONE;
        if (drag == DRAG_ICON) {
            if (s_drag_moved && s_drag_icon >= 0) {
                /* let go over the Recycle Bin: into it; anywhere else it stays there */
                int bin = -1;
                for (int i = 0; i < dk_items_count(); i++) {
                    const dk_icon_t *it = dk_items_at(i);
                    if (it->kind == DKI_SYS && it->sys == DKS_BIN && i != s_drag_icon &&
                        tui_rect_contains(dk_items_rect(i), col, row)) bin = i;
                }
                const uint32_t m = icon_mask() & icon_bit(s_drag_icon) ? icon_mask() : icon_bit(s_drag_icon);
                if (bin >= 0 && !(m & icon_bit(bin))) {
                    /* they do not come back sitting on the bin: back to their column */
                    for (int i = 0; i < dk_items_count() && i < 32; i++)
                        if (m & icon_bit(i)) dk_items_at(i)->flags &= (uint8_t)~DKI_F_MOVED;
                    dk_do(A_ITEM_DELETE, s_drag_icon);
                } else {
                    for (int i = 0; i < dk_items_count() && i < 32; i++) if (m & icon_bit(i)) dk_items_dropped(i);
                }
            }
            if (!s_drag_moved && s_touch_layout && ev->source == LS_ISRC_TOUCH && s_drag_icon >= 0)
                dk_items_open(s_drag_icon);
            s_drag_icon = -1;
            s_drag_moved = false;
            return true;
        }
        s_pressed_start = false;
        dk_win_t *w = dk_win(s_drag_win);
        if (drag == DRAG_MOVE && w) {
            const tui_rect work = dk_work();
            /* A shell window let go on the left or right edge takes that half;
               an app window keeps its preset size wherever it is put. */
            if (col <= 0 && s_drag_moved && w->kind != DK_APP) {          /* to the left edge: the left half */
                w->x = 0; w->y = 0; w->w = work.w / 2; w->h = work.h;
            } else if (col >= work.w - 1 && s_drag_moved && w->kind != DK_APP) {
                w->x = work.w - work.w / 2; w->y = 0; w->w = work.w / 2; w->h = work.h;
            } else {
                w->x = s_outline.x;
                w->y = s_outline.y;
            }
            clamp(w);
            remember_place(w);
        } else if (drag == DRAG_KEY && w) {
            tui_rect o;
            dk_win_rects(w, &o, NULL);
            const int at = row < o.y || row >= o.y + title_height() ? 0 : title_key_at(w, o, col);
            if (at == s_drag_key) {
                dk_anim_key(w->id, at);
                if (at == KEY_CLOSE) ls_desk_close(w->id);
                else if (at == KEY_MAX) ls_desk_maximize(w->id);
                else if (at == KEY_MIN) ls_desk_minimize(w->id);
            }
        } else if (drag == DRAG_CLIENT && w && s_drag_moved && w->kind == DK_SHELL) {
            /* a row dragged out of the folder window and let go on the desktop */
            if (w->shell == DK_SHELL_FOLDER && row < bar && !win_at(col, row)) dk_folder_drop(col, row);
            else if (row == s_down_row && abs(col - s_down_col) <= 2) {
                /* the pointer slid a cell or two along a button: still its click */
                tui_rect c;
                dk_win_rects(w, NULL, &c);
                dk_shell_tap(w, c, s_down_col, s_down_row);
            }
        } else if (drag == DRAG_CLIENT && w && s_drag_moved) {
            client_finger(ev, false);               /* the end of a drag inside the app */
        } else if (drag == DRAG_CLIENT && w && !s_drag_moved && ev->button == LS_IBTN_LEFT) {
            tui_rect c;
            dk_win_rects(w, NULL, &c);
            client_finger(ev, false);
            if (w->kind == DK_SHELL) dk_shell_tap(w, c, col, row);
            else if (s_down_was_front) dk_compat_tap(col - c.x, row - c.y);
            else dk_compat_tap_later(w, col - c.x, row - c.y);    /* the click that raised it still clicks */
        } else if (drag == DRAG_NONE && dk_menu_depth()) {
            dk_menu_pointer(ev);
        }
        s_drag_moved = false;
        return true;
    }
    if (ev->kind != LS_IEV_PTR_DOWN) return true;

    /* A press. */
    const int64_t now = esp_timer_get_time();
    /* The PC page counts a second press within 400 ms itself (it does not see
       the link's jitter). The owner's double-click time decides: at 400 ms
       and up the page's count stands and the board's clock adds the slower
       pairs; set shorter, only the board's clock is believed. */
    const int64_t dbl_us = (int64_t)dk_shell_dbl_ms() * 1000;
    const bool dbl = ev->button == LS_IBTN_LEFT &&
                     ((ev->clicks >= 2 && dbl_us >= 400000) ||
                      (col == s_last_down_col && row == s_last_down_row && s_last_down_us >= 0 && now - s_last_down_us < dbl_us));
    s_click_dbl = dbl;
    s_click_touch = ev->source == LS_ISRC_TOUCH;
    s_last_down_us = dbl ? -1 : now;
    s_last_down_col = col;
    s_last_down_row = row;
    s_drag_moved = false;
    if (s_kbd_mode) { s_kbd_mode = 0; remember_place(dk_win(s_kbd_win)); }
    switch_commit(false);

    /* The taskbar's Start closes its own menu; any other press outside a
       menu closes it and does nothing else. */
    const bool taskbar = row == bar || (s_touch_layout && row == bar - 1);
    if (taskbar && col < TB_START_W && ev->button == LS_IBTN_LEFT) { s_pressed_start = true; toggle_start(); return true; }
    if (dk_menu_depth()) return dk_menu_pointer(ev);

    if (taskbar && col >= s_tray_x) { tray_click(tray_hit(col), ev->button); return true; }
    if (taskbar) {
        const int id = task_hit(col);
        dk_win_t *w = dk_win(id);
        if (!w) {
            /* the bar itself: how the windows are laid out */
            if (ev->button == LS_IBTN_RIGHT) dk_menu_open(M_TASKBAR, 0, col, row);
            return true;
        }
        if (ev->button == LS_IBTN_RIGHT) { dk_menu_open(M_WINDOW, w->id, col, row); return true; }
        if (w == dk_front_win()) ls_desk_minimize(w->id);
        else ls_desk_raise(w->id);
        return true;
    }

    dk_win_t *w = win_at(col, row);
    if (!w) {
        const int ic = dk_items_hit(col, row);
        s_desk_keys = true;                         /* the desktop has the keys until a window is clicked */
        if (ev->button == LS_IBTN_RIGHT) {
            s_ctx_col = col;
            s_ctx_row = row;
            if (ic >= 0) {
                if (!(icon_mask() & icon_bit(ic))) s_icon_mask = 0;    /* outside the group: this one alone */
                else s_icon_mask = icon_mask();
                s_icon_sel = ic;
                dk_menu_open(M_ICON, ic, col, row);
            } else dk_menu_open(M_DESKTOP, 0, col, row);
            return true;
        }
        if (ev->button != LS_IBTN_LEFT) return true;
        if (ic < 0 && dk_gadgets_click(col, row)) { s_icon_sel = -1; return true; }
        if (ic >= 0 && dbl && !(s_touch_layout && ev->source == LS_ISRC_TOUCH)) dk_items_open(ic);
        else if (ic >= 0 && (ev->mods & LS_IMOD_CTRL)) {
            /* Ctrl+click: this one joins the selection, or leaves it */
            uint32_t m = icon_mask() ^ icon_bit(ic);
            s_icon_mask = m;
            if (m & icon_bit(ic)) s_icon_sel = ic;
            else if (!m) s_icon_sel = -1;
            else for (int i = 0; i < 32; i++) if (m & icon_bit(i)) { s_icon_sel = i; break; }
        } else if (ic >= 0 && (ev->mods & LS_IMOD_SHIFT) && s_icon_sel >= 0) {
            /* Shift+click: from the icon with the keys to this one */
            const int a = s_icon_sel < ic ? s_icon_sel : ic, b = s_icon_sel < ic ? ic : s_icon_sel;
            uint32_t m = 0;
            for (int i = a; i <= b; i++) m |= icon_bit(i);
            s_icon_mask = m | icon_bit(s_icon_sel);
        } else {
            if (ic != s_icon_sel && ic >= 0) dk_anim_icon(ic);
            /* a press on one of several keeps them all: the group can be dragged */
            const uint32_t m = icon_mask();
            const bool add = ic < 0 && (ev->mods & LS_IMOD_CTRL);      /* Ctrl held over the ground: the band adds */
            s_icon_mask = add || (ic >= 0 && (m & icon_bit(ic))) ? m : 0;
            s_band_keep = add ? m : 0;
            if (ic >= 0 || !(ev->mods & LS_IMOD_CTRL)) s_icon_sel = ic;
            s_down_col = col;
            s_down_row = row;
            s_drag_moved = false;
            if (ic >= 0) {
                const tui_rect r = dk_items_rect(ic);
                s_drag = DRAG_ICON;
                s_drag_icon = ic;
                s_drag_dx = col - r.x;
                s_drag_dy = row - r.y;
                for (int i = 0; i < dk_items_count() && i < 32; i++) {
                    const tui_rect g = dk_items_rect(i);
                    s_grp_dx[i] = (int16_t)(col - g.x);
                    s_grp_dy[i] = (int16_t)(row - g.y);
                }
            } else {
                s_drag = DRAG_BAND;                 /* the ground: a rubber band from here */
            }
        }
        return true;
    }
    const bool was_front = w == dk_front_win();
    if (!was_front) ls_desk_raise(w->id);
    tui_rect o, c;
    dk_win_rects(w, &o, &c);
    if (native_window(w) && tui_rect_contains(c, col, row) && ev->button != LS_IBTN_LEFT) {
        if (dk_compat_prepare(w, c) && !was_front) native_input(w, ev);
        return true;
    }
    if (ev->button == LS_IBTN_RIGHT) {
        /* An app laid out for the desk may have a menu of its own under the right button. */
        if (w->kind == DK_APP && tui_rect_contains(c, col, row) && dk_compat_prepare(w, c) &&
            ls_dui_context_fire(col - c.x, row - c.y)) return true;
        context_menu_for(w, col, row, row == o.y);
        return true;
    }
    if (ev->button != LS_IBTN_LEFT) return true;
    if (row < o.y + title_height()) { title_press(w, o, col, row, dbl); return true; }
    /* No edge or corner drags a size: the grip on the corner cell steps the
       presets (Small, Medium, Large), and nothing else does anything. */
    if (on_grip(w, o, col, row)) { set_size(w, size_next(w)); return true; }
    if (col == o.x || col == o.x + o.w - 1 || row == o.y + o.h - 1) return true;    /* the frame */
    if (has_bar(w) && row == c.y - 1) {
        const int j = dk_menubar_hit(c.x, c.y - 1, BAR_NAMES, BAR_N, col, row);
        if (j >= 0) bar_show(w, j, false);
        return true;
    }
    if (w->kind == DK_APP && was_front && tui_rect_contains(c, col, row)) {
        const int j = dk_compat_shell_hit(w, col - c.x, row - c.y, NULL);
        if (j >= 0) { own_bar_show(w, j, false); return true; }
    }
    if (tui_rect_contains(c, col, row)) {
        s_drag = DRAG_CLIENT;
        s_drag_win = w->id;
        s_down_col = col;
        s_down_row = row;
        s_down_was_front = was_front;
        if (w->kind == DK_SHELL) dk_dialogs_press(w, c, col, row);
        if (w->kind == DK_APP && dk_compat_prepare(w, c)) {
            client_finger(ev, true);
            if (!was_front) native_input(w, ev);
        }
    }
    return true;
}

bool ls_desk_active(void) { return s_on; }

static bool s_node_mouse_trace;
static struct {
    int x, y, col, row, cw, ch;
    uint8_t buttons;
    uint32_t left_at;
    int left_col, left_row;
    bool left_pending;
} s_node_mouse;

static bool desk_node_mouse(const ls_input_ev_t *report)
{
    if (report->button || !s_on || ls_tui_locked()) {
        if (s_node_mouse.buttons && s_on && !ls_tui_locked()) {
            const ls_input_ev_t cancel = {.source = LS_ISRC_BLE, .kind = LS_IEV_RELEASE_ALL};
            ls_desk_input(&cancel);
        }
        s_node_mouse.buttons = 0;
        s_node_mouse.left_pending = false;
        return true;
    }
    int cw, ch;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0 || s_cols <= 0 || s_rows <= 0) return true;

    /* Keep fractional-cell movement even when the normal cursor hides. */
    if (cw != s_node_mouse.cw || ch != s_node_mouse.ch ||
        (s_ptr_col >= 0 && (s_ptr_col != s_node_mouse.col || s_ptr_row != s_node_mouse.row))) {
        s_node_mouse.x = (s_ptr_col >= 0 ? s_ptr_col : s_cols / 2) * cw + cw / 2;
        s_node_mouse.y = (s_ptr_row >= 0 ? s_ptr_row : s_rows / 2) * ch + ch / 2;
        s_node_mouse.cw = cw;
        s_node_mouse.ch = ch;
    }
    const int x = s_node_mouse.x + report->axes[0], y = s_node_mouse.y + report->axes[1];
    const int w = s_cols * cw, h = s_rows * ch;
    s_node_mouse.x = x < 0 ? 0 : x >= w ? w - 1 : x;
    s_node_mouse.y = y < 0 ? 0 : y >= h ? h - 1 : y;
    s_node_mouse.col = s_node_mouse.x / cw;
    s_node_mouse.row = s_node_mouse.y / ch;
    const uint8_t buttons = (report->buttons & 1) | ((report->buttons & 2) << 1);
    ls_input_ev_t event = {
        .kind = LS_IEV_PTR_MOVE, .source = LS_ISRC_BLE, .buttons = s_node_mouse.buttons,
        .col = s_node_mouse.col, .row = s_node_mouse.row,
        .px = s_node_mouse.x, .py = s_node_mouse.y,
    };
    if (report->axes[0] || report->axes[1]) ls_desk_input(&event);
    for (int b = LS_IBTN_LEFT; b <= LS_IBTN_RIGHT; b++) {
        const uint8_t bit = 1u << b;
        if (!((buttons ^ event.buttons) & bit)) continue;
        event.buttons ^= bit;
        event.button = b;
        event.kind = buttons & bit ? LS_IEV_PTR_DOWN : LS_IEV_PTR_UP;
        event.clicks = 1;
        if (b == LS_IBTN_LEFT && event.kind == LS_IEV_PTR_DOWN) {
            if (s_node_mouse.left_pending && report->seq - s_node_mouse.left_at <= (uint32_t)dk_shell_dbl_ms() &&
                s_node_mouse.left_col == event.col && s_node_mouse.left_row == event.row)
                event.clicks = 2;
            s_node_mouse.left_pending = event.clicks == 1;
            s_node_mouse.left_at = report->seq;
            s_node_mouse.left_col = event.col;
            s_node_mouse.left_row = event.row;
        }
        ls_desk_input(&event);
    }
    s_node_mouse.buttons = buttons;
    if (report->wheel) {
        event.kind = LS_IEV_WHEEL;
        event.wheel = report->wheel;
        ls_desk_input(&event);
    }
    if (__atomic_load_n(&s_node_mouse_trace, __ATOMIC_RELAXED))
        printf("desk mouse node=%lu at=%llu col=%d row=%d dx=%d dy=%d buttons=%u wheel=%d\n",
               (unsigned long)report->seq, (unsigned long long)(esp_timer_get_time() / 1000),
               event.col, event.row, report->axes[0], report->axes[1], (unsigned)report->buttons, report->wheel);
    return true;
}

bool ls_desk_input(const ls_input_ev_t *ev)
{
    if (ev && ev->kind == LS_IEV_NODE_MOUSE) return desk_node_mouse(ev);
    if (!s_on || !ev) return false;
    if (ls_tui_locked()) {
        if (!s_native_locked) native_life(dk_front_win(), false);
        s_native_locked = true;
        return false;
    }
    if (s_native_locked) { native_life(dk_front_win(), true); s_native_locked = false; }
    if (dk_menu_depth() && !s_native_menu) native_cancel();
    s_native_menu = dk_menu_depth() != 0;
    /* Resets must release the app in full/focused mode as well. */
    if (ev->kind >= LS_IEV_RELEASE_ALL) {
        native_input(dk_front_win(), ev);
        if (ev->kind != LS_IEV_RELEASE_ALL) {
            if (ev->kind == LS_IEV_FOCUS_LOST || ev->kind == LS_IEV_PAUSE) cancel_client_finger();
            return true;
        }
    }
    if (ev->kind == LS_IEV_RELEASE_ALL) {
        s_node_mouse.buttons = 0;
        s_node_mouse.left_pending = false;
        ls_tui_touch_client_clear();
        s_drag = DRAG_NONE;
        s_pressed_start = false;
        return true;
    }
    if (s_pairing_op) {
        const bool key = ev->kind == LS_IEV_KEY_DOWN &&
                         (ev->key == LS_TK_ESC || ev->ch == 'c' || ev->ch == 'C');
        const bool tap = ev->kind == LS_IEV_PTR_UP && ev->button == LS_IBTN_LEFT &&
                         tui_rect_contains(s_pairing_cancel, ev->col, ev->row);
        if ((key || tap) && hid_cancel) hid_cancel(s_pairing_op);
        return true;
    }
    if (dk_anim_splash_on() && (ev->kind == LS_IEV_KEY_DOWN || ev->kind == LS_IEV_PTR_DOWN)) {
        dk_anim_splash_end();                     /* the welcome gets out of the way */
        return true;
    }
    if (ev->kind >= LS_IEV_PTR_MOVE && ev->kind <= LS_IEV_WHEEL) {
        if (s_touch_layout)
            s_pointer_until = ev->source == LS_ISRC_TOUCH ? 0 : esp_timer_get_time() + 3000000;
        if (ev->kind == LS_IEV_PTR_MOVE || ev->kind == LS_IEV_PTR_DOWN) hover_at(ev->col, ev->row);
    }
    const dk_win_t *sd = dk_win_shell(DK_SHELL_SHUTDOWN);
    if (sd && ev->kind == LS_IEV_PTR_DOWN) {
        tui_rect o;
        dk_win_rects(sd, &o, NULL);
        if (!tui_rect_contains(o, ev->col, ev->row)) return true;     /* modal: the rest is dimmed */
    }
    const bool small = small_desk(s_cols, s_rows);
    dk_win_t *front = dk_front_win();
    if (front && !dk_menu_depth()) native_input(front, ev);
    if ((s_full || small) && front && front->kind == DK_APP) {
        /* Full screen: everything to the app but the key that leaves it. */
        if (ev->kind == LS_IEV_KEY_DOWN) {
            if (ev->key == LS_TK_F11 || ((ev->mods & LS_IMOD_ALT) && ev->key == LS_TK_ENTER)) {
                if (!small) ls_desk_fullscreen(false);
                return true;
            }
            ls_tui_router_key_direct((ls_tk_t)ev->key, ev->ch);
        } else if (ev->kind == LS_IEV_PTR_DOWN && ev->button == LS_IBTN_LEFT) {
            s_drag = DRAG_CLIENT;
            s_drag_win = front->id;
            s_down_was_front = true;
            s_down_col = ev->col; s_down_row = ev->row;
            s_drag_moved = false;
            client_finger(ev, true);
        } else if (ev->kind == LS_IEV_PTR_MOVE && s_drag == DRAG_CLIENT) {
            if (ev->col != s_down_col || ev->row != s_down_row) s_drag_moved = true;
            client_finger(ev, true);
        } else if (ev->kind == LS_IEV_PTR_UP && ev->button == LS_IBTN_LEFT && s_drag == DRAG_CLIENT) {
            client_finger(ev, false);
            s_drag = DRAG_NONE;
            if (!s_drag_moved) ls_tui_router_touch_direct(ev->col, ev->row);
        } else if (ev->kind == LS_IEV_WHEEL) {
            ls_tui_pointer_set(ev->col,ev->row);
            for (int i=0, n=abs(ev->wheel); i<n; i++)
                ls_tui_router_key_direct(ev->wheel > 0 ? LS_TK_WHEEL_DOWN : LS_TK_WHEEL_UP, 0);
            ls_tui_pointer_set(-1,-1);
        }
        return true;
    }
    switch (ev->kind) {
    case LS_IEV_KEY_DOWN: return desk_key((ls_tk_t)ev->key, ev->ch, ev->mods);
    case LS_IEV_KEY_UP:
        if (s_sw_on && !s_sw_sticky && (ev->key == LS_TK_CTRL || ev->key == LS_TK_ALT)) switch_commit(true);
        return true;
    case LS_IEV_PTR_MOVE: case LS_IEV_PTR_DOWN: case LS_IEV_PTR_UP: case LS_IEV_WHEEL:
        return desk_pointer(ev);
    default:
        return false;
    }
}

/* ----------------------------------------------- today's input, adapted -- */

static bool hook_key(ls_tk_t k, char ch)
{
    if (!s_on || ls_tui_locked()) return ls_tui_router_key_direct(k, ch);
    ls_input_ev_t e = {.source = LS_ISRC_TERM, .col = (int16_t)s_ptr_col, .row = (int16_t)s_ptr_row};
    if (k == LS_TK_WHEEL_UP || k == LS_TK_WHEEL_DOWN) {
        e.kind = LS_IEV_WHEEL;
        e.wheel = k == LS_TK_WHEEL_DOWN ? 1 : -1;
    } else {
        e.kind = LS_IEV_KEY_DOWN;
        e.key = (uint16_t)k;
        e.ch = ch;
    }
    return ls_desk_input(&e);
}

/* A tap from the tap queue: a press and release on one cell. */
static bool hook_touch(int col, int row)
{
    if (!s_on || ls_tui_locked()) return ls_tui_router_touch_direct(col, row);
    if (s_touch_layout && (s_synth_down || s_swipe_win >= 0)) return true; /* this gesture already started a drag */
    ls_input_ev_t e = {.kind = LS_IEV_PTR_DOWN, .source = s_touch_layout ? LS_ISRC_TOUCH : LS_ISRC_TERM, .button = LS_IBTN_LEFT,
                       .buttons = 1, .clicks = 1, .col = (int16_t)col, .row = (int16_t)row};
    ls_desk_input(&e);
    e.kind = LS_IEV_PTR_UP;
    e.buttons = 0;
    ls_desk_input(&e);
    return true;
}

/* Poll the original grid finger, never the app's translated finger. Feeding
   client coordinates back here subtracts the window origin on every draw.
   A press that moved is a drag; one that did not becomes a tap by itself. */
static bool start_scroll(int col, int row, int y)
{
    dk_win_t *w = dk_front_win();
    if (!w || w->kind != DK_SHELL || dk_menu_depth() || win_at(col, row) != w) return false;
    tui_rect c;
    dk_win_rects(w, NULL, &c);
    const bool list = w->shell == DK_SHELL_CPL ? dk_cpl_swipe(col, row) :
                      w->shell == DK_SHELL_DISPLAY ? dk_sheet_swipe(col, row) :
                      w->shell == DK_SHELL_KEYBOARD ? dk_keyboard_swipe(c, col, row) :
                      dk_dialogs_swipe(w, c, col, row);
    if (!list) return false;
    s_swipe_win = w->id;
    s_swipe_y = y;
    return true;
}

static void scroll_finger(int y)
{
    dk_win_t *w = dk_win(s_swipe_win);
    if (!w) return;
    const int rows = (s_swipe_y - y) / 26;
    s_swipe_y -= rows * 26;
    if (w->shell == DK_SHELL_DISPLAY) dk_sheet_scroll(rows);
    else for (int i = 0; i < abs(rows); i++)
        dk_shell_key(w, rows > 0 ? LS_TK_WHEEL_DOWN : LS_TK_WHEEL_UP, 0);
}

static void poll_finger(void)
{
    if (!s_attached) return;
    int sc, sr, c, r;
    const bool held = ls_tui_touch_input_held(&sc, &sr, &c, &r);
    ls_input_ev_t e = {.source = s_touch_layout ? LS_ISRC_TOUCH : LS_ISRC_TERM, .button = LS_IBTN_LEFT, .clicks = 1};
    if (held) {
        int x = 0, y = 0, x0 = 0, y0 = 0;
        ls_tui_touch_input_px(&x, &y, &x0, &y0, NULL);
        /* Match the glass tap slop before treating a short movement as a drag. */
        const bool moved = s_touch_layout ? abs(x - x0) > 32 || abs(y - y0) > 32 : c != sc || r != sr;
        if (s_swipe_win >= 0 || (s_touch_layout && !s_synth_down && moved &&
                                abs(y - y0) > abs(x - x0) && start_scroll(sc, sr, y0))) {
            scroll_finger(y);
            return;
        }
        if (!s_synth_down && moved) {
            e.px=(int16_t)x0; e.py=(int16_t)y0;
            e.kind = LS_IEV_PTR_DOWN; e.buttons = 1; e.col = (int16_t)sc; e.row = (int16_t)sr;
            ls_desk_input(&e);
            s_synth_down = true;
            s_synth_col = sc; s_synth_row = sr;
        }
        if (s_synth_down) {
            e.px=(int16_t)x; e.py=(int16_t)y;
            e.kind = LS_IEV_PTR_MOVE; e.buttons = 1; e.col = (int16_t)c; e.row = (int16_t)r;
            ls_desk_input(&e);
            s_synth_col = c; s_synth_row = r;
            s_synth_px = x; s_synth_py = y;
        }
    } else if (s_swipe_win >= 0) {
        s_swipe_win = -1;
    } else if (s_synth_down) {
        e.px=(int16_t)s_synth_px; e.py=(int16_t)s_synth_py;
        e.kind = LS_IEV_PTR_UP; e.buttons = 0; e.col = (int16_t)s_synth_col; e.row = (int16_t)s_synth_row;
        ls_desk_input(&e);
        s_synth_down = false;
    }
}

void ls_desk_attach(bool on)
{
    s_attached = on;
    s_synth_down = false;
    s_swipe_win = -1;
    if (on) ls_tui_router_set_hooks(hook_key, hook_touch);
    else ls_tui_router_set_hooks(NULL, NULL);
}

/* ------------------------------------------------- desktop resolution -- */

/* The desk's grid no longer follows the PC window: free sizes broke apps (a
   MAP cannot run at every size). The owner picks a resolution, kept in the
   desk word W_RES like the other desk choices, and the page scales its cells
   to fit the window, letterboxed. Never chosen: 120x45. "Fit the PC window"
   follows the window as before. 80x30 is not offered: below 100x30 the desk
   shows the front app alone, with no windows. The MAP runs at all three
   (160 columns at most); 120x45 is the largest it redraws in pieces. */
enum { W_RES = 21 };
static const struct { uint16_t c, r; } RES[] = { {100, 37}, {120, 45}, {148, 50} };
#define RES_N ((int)(sizeof(RES) / sizeof(RES[0])))

int ls_desk_res_count(void) { return RES_N; }
bool ls_desk_res_at(int i, int *cols, int *rows)
{
    if (i < 0 || i >= RES_N) return false;
    if (cols) *cols = RES[i].c;
    if (rows) *rows = RES[i].r;
    return true;
}
bool ls_desk_res_get(int *cols, int *rows)
{
    const uint32_t v = dk_sys_saved_word(W_RES);
    int c = (int)(v & 0x3FF), r = (int)(v >> 10 & 0x3FF);
    /* Never chosen: 120 x 45, the largest the MAP redraws in pieces. "Fit the
       PC window" is saved as a valid word with no size. */
    if (!(v & W_VALID)) { c = RES[1].c; r = RES[1].r; }
    if (c < DESK_MIN_COLS || r < DESK_MIN_ROWS) return false;
    if (cols) *cols = c;
    if (rows) *rows = r;
    return true;
}
/* Hold the desk at cols x rows (0, 0: follow the PC window again); saved,
   and the grid changes now where the screen is a terminal. False for a size
   the desk cannot use, or where the screen keeps its own grid. */
bool ls_desk_res_set(int cols, int rows)
{
    if (!cols && !rows) { dk_sys_save_word(W_RES, W_VALID); return true; }
    if (cols < DESK_MIN_COLS || rows < DESK_MIN_ROWS || cols > 384 || rows > 112) return false;
    dk_sys_save_word(W_RES, W_VALID | (uint32_t)cols | (uint32_t)rows << 10);
    return !s_on || !ls_rterm_request_grid || ls_rterm_request_grid(cols, rows);
}
/* Control Panel > Display, "Desktop area" (a drop-down, SH_DROP): row 0
   follows the PC window, rows 1.. are the presets. */
int dk_res_rows(void) { return RES_N + 1; }
int dk_res_row(void)
{
    int c, r;
    if (!ls_desk_res_get(&c, &r)) return 0;
    for (int i = 0; i < RES_N; i++) if (RES[i].c == c && RES[i].r == r) return i + 1;
    return 0;
}
void dk_res_pick(int v)
{
    int c = 0, r = 0;
    if (v > 0 && !ls_desk_res_at(v - 1, &c, &r)) return;
    ls_desk_res_set(c, r);
}
void dk_res_row_text(int v, char *b, size_t n)
{
    int c, r;
    if (v > 0 && ls_desk_res_at(v - 1, &c, &r)) snprintf(b, n, "%d by %d cells", c, r);
    else snprintf(b, n, "Fit the PC window");
}

bool ls_desk_grid_hold(int *cols, int *rows)
{
    int c, r;
    if (!s_on || !ls_desk_res_get(&c, &r)) return false;
    *cols = c;
    *rows = r;
    return true;
}

void ls_desk_set_enabled(bool on)
{
    if (on == s_on) return;
    s_on = on;
    ls_tui_touch_client_clear();
    dk_menu_close_all();
    s_drag = DRAG_NONE;
    s_full = false;
    ls_tui_router_set_globals(!on);
    ls_desk_attach(on);
    /* Apps in windows draw their desk forms: one-row keys, no keypads. */
    ls_tui_set_compact(on);
    s_kbd_mode = 0;
    s_sw_on = false;
    if (!on) {
        /* what the owner arranged is kept before the desk goes */
        for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used) remember_place(&s_w[i]);
        dk_store_flush();
        ls_tui_screen_set_full(false);
        dk_compat_release();
        for (int i = 0; i < DK_WIN_SLOTS; i++) if (s_w[i].used) dk_compat_forget(&s_w[i]);
        s_last_front = -1;
        palette_leave();
    }
    if (on) {
        /* What the owner chose last time, from before the reboot. */
        const dk_prefs_t p = load_prefs();
        dk_prefs_set(&p);
        dk_wall_set(p.wall);
        palette_apply();
        dk_items_load();
        s_res_pending = true;                 /* the saved resolution, at the first frame */
    }
    s_cols = s_rows = 0;
    ls_tui_invalidate();
}

bool ls_desk_enabled(void) { return s_on; }

/* --------------------------------------------------------------- console -- */

/* The console runs on its own task; what changes the desk is done by the
   UI task at its next frame. One request at a time. */
static char s_req[2][24];
static volatile int s_req_n;          /* 0 none, else argc of the request */

static void apply_console(void)
{
    const int n = __atomic_load_n(&s_req_n, __ATOMIC_ACQUIRE);
    if (!n) return;
    const char *verb = s_req[0], *arg = n > 1 ? s_req[1] : "";
    if (!strcmp(verb, "on") || !strcmp(verb, "off")) ls_desk_set_enabled(verb[1] == 'n');
    else if (!strcmp(verb, "res")) {
        /* 'desk res 120x45', or 'desk res auto' to follow the PC window again */
        int c = 0, r = 0;
        if (strcmp(arg, "auto") && sscanf(arg, "%dx%d", &c, &r) != 2) printf("desk: res WxH or auto\n");
        else if (!ls_desk_res_set(c, r)) printf("desk: res %s not taken (100x30 at least; a screen with glass keeps its grid)\n", arg);
    } else if (!strcmp(verb, "theme")) {
        /* Any scheme by the start of its name: bay, classic, synth, vfd... */
        int t = -1;
        for (int i = 0; i < dk_scheme_count() && t < 0; i++)
            if (!strncasecmp(dk_scheme_name(i), arg, strlen(arg))) t = i;
        if (t < 0) printf("desk: no scheme '%s'\n", arg);
        else ls_desk_set_theme(t);
    } else if (!strcmp(verb, "focus")) {
        if (!strcmp(arg, "off")) ls_desk_focus(false);
        else {
            if (!s_on) ls_desk_set_enabled(true);
            if (arg[0] && ls_desk_open_app(arg) < 0) printf("desk: no app '%s'\n", arg);
            else ls_desk_focus(true);
        }
    }
    else if (!strcmp(verb, "open")) {
        if (!s_on) ls_desk_set_enabled(true);
        if (!ls_desk_shell_open(arg, -1) && ls_desk_open_app(arg) < 0) printf("desk: no app '%s'\n", arg);
    } else if (!strcmp(verb, "close")) {
        const int id = ls_desk_front();
        if (id >= 0) ls_desk_close(id);
    }
    __atomic_store_n(&s_req_n, 0, __ATOMIC_RELEASE);
}

int ls_desk_console(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "mouse")) {
        if (argc == 3)
            __atomic_store_n(&s_node_mouse_trace, !strcmp(argv[2], "trace"), __ATOMIC_RELAXED);
        printf("desk mouse at=%llu trace=%s\n", (unsigned long long)(esp_timer_get_time() / 1000),
               __atomic_load_n(&s_node_mouse_trace, __ATOMIC_RELAXED) ? "on" : "off");
        return 0;
    }
    if (argc < 2) {
        printf("desk: %s, theme %s, %d window%s, %d PSRAM block%s\n", s_on ? "on" : "off",
               ls_desk_theme_name(ls_desk_theme()), s_nz, s_nz == 1 ? "" : "s",
               dk_compat_blocks(), dk_compat_blocks() == 1 ? "" : "s");
        printf("desk on|off, desk theme <scheme>, desk open <app|control|run|tasks|bin|folder>,\n"
               "desk focus [app|off], desk close, desk list, desk icons,\n"
               "desk res [WxH|auto]\n");
        return 0;
    }
    if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off") || !strcmp(argv[1], "close") || !strcmp(argv[1], "focus") ||
        ((!strcmp(argv[1], "theme") || !strcmp(argv[1], "open") || !strcmp(argv[1], "res")) && argc >= 3)) {
        if (__atomic_load_n(&s_req_n, __ATOMIC_ACQUIRE)) { printf("desk: busy, try again\n"); return 1; }
        snprintf(s_req[0], sizeof(s_req[0]), "%s", argv[1]);
        snprintf(s_req[1], sizeof(s_req[1]), "%s", argc >= 3 ? argv[2] : "");
        __atomic_store_n(&s_req_n, argc >= 3 ? 2 : 1, __ATOMIC_RELEASE);
        printf("desk: %s%s%s\n", argv[1], argc >= 3 ? " " : "", argc >= 3 ? argv[2] : "");
        return 0;
    }
    if (!strcmp(argv[1], "cost")) {
        for (int k = 0; k < DC_N; k++) {
            printf("desk cost %-16s avg %6lu us  max %6lu us\n", DC_NAME[k], (unsigned long)s_dc_avg[k], (unsigned long)s_dc_max[k]);
            s_dc_max[k] = 0;
        }
        uint64_t all = 0;
        for (int k = 0; k < DC_N; k++) all += s_dc_sum[k];
        printf("desk cost %lu frames, %lu us a frame (mean)\n", (unsigned long)s_dc_frames,
               (unsigned long)(s_dc_frames ? all / s_dc_frames : 0));
        for (int k = 0; k < DC_N; k++) {
            printf("desk cost %-16s mean %6lu us\n", DC_NAME[k], (unsigned long)(s_dc_frames ? s_dc_sum[k] / s_dc_frames : 0));
            s_dc_sum[k] = 0;
        }
        s_dc_frames = 0;
        return 0;
    }
    if (!strcmp(argv[1], "res")) {
        /* the resolution the desk holds, and the ones it offers */
        int c, r;
        if (ls_desk_res_get(&c, &r)) printf("desk: res %dx%d (held; the page scales it)\n", c, r);
        else printf("desk: res auto (the grid follows the PC window)\n");
        printf("desk: res");
        for (int i = 0; ls_desk_res_at(i, &c, &r); i++) printf(" %dx%d", c, r);
        printf(" auto\n");
        return 0;
    }
    if (!strcmp(argv[1], "icons")) {
        /* what is on the desktop and in the bin, as the store has it */
        for (int i = 0; i < dk_items_count(); i++) {
            const dk_icon_t *it = dk_items_at(i);
            const tui_rect r = dk_items_rect(i);
            char what[48];
            dk_items_what(it, what, sizeof(what));
            printf("desk: icon %2d %-15s %3d,%-3d %s%s\n", i, dk_items_label(it), r.x, r.y, what,
                   it->flags & DKI_F_MOVED ? " (placed)" : "");
        }
        printf("desk: %d in the bin, gadgets %d, double-click %d ms\n", dk_items_binned(NULL, 0), dk_shell_gadgets(), dk_shell_dbl_ms());
        return 0;
    }
    if (!strcmp(argv[1], "list")) {
        ls_desk_win_info_t wi;
        for (int z = 0; ls_desk_window_at(z, &wi); z++)
            printf("desk: %d %-20s %3d,%-3d %3dx%-3d %s%s%s\n", wi.id, wi.title, wi.x, wi.y, wi.w, wi.h,
                   wi.state == LS_DESK_WIN_MIN ? "min" : wi.state == LS_DESK_WIN_MAX ? "max" : "normal",
                   wi.front ? " front" : "", wi.has_snapshot ? " snapshot" : "");
        return 0;
    }
    printf("desk: unknown '%s'\n", argv[1]);
    return 1;
}
