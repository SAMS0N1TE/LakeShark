extern _Bool ls_lap_mic_active(void) __attribute__((weak));
#include "esp_attr.h"
#include "ls_board.h"
/* Router. See ls_tui_screen.h for the contract it enforces. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "ls_tui_screen.h"
#include "ls_trail.h"
#include "ls_keyboard.h"
#include "ls_lap.h"
#include "ls_keypad.h"
#include "ls_notify.h"
#include "ls_route_live.h"
#include "ls_numpad.h"
#include "ls_picker.h"
#include "ls_tui_touch.h"
#include <stdlib.h>
#include "ls_options.h"
#include "ls_tui_chrome.h"
#include "ls_gauge.h"
#include "ls_tui_ui.h"
#include "ls_i18n.h"

#include "esp_timer.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_trans_mux = portMUX_INITIALIZER_UNLOCKED;
#define TRANS_LOCK() portENTER_CRITICAL(&s_trans_mux)
#define TRANS_UNLOCK() portEXIT_CRITICAL(&s_trans_mux)
#else
#define TRANS_LOCK() ((void)0)
#define TRANS_UNLOCK() ((void)0)
#endif

#include <stdio.h>
#include <string.h>

#include "ls_anim.h"
#include "ls_app.h"
#include "ls_text.h"
#include "ls_textpack.h"
#include "ls_theme.h"
#include "ls_cold.h"
#include "ls_slide.h"
#if LS_HAS_SLIDES
#include "ls_slide_ui.h"
extern bool ls_home_deep(void) __attribute__((weak));
#endif

#define MAX_SCREENS LS_TUI_MAX_SCREENS

static bool s_locked;
static int s_unlock_step;
static const ls_tui_lock_page_t *s_lock_page;
void ls_tui_set_lock_page(const ls_tui_lock_page_t *page) { s_lock_page = page; }

/* The two-tap page below is the bench's: on a board ls_lock's page is the
   lock, and with none installed nothing locks (there is no way back out). */
#ifdef ESP_PLATFORM
#define LOCK_FALLBACK 0
#else
#define LOCK_FALLBACK 1
#endif

void ls_tui_set_locked(bool locked)
{
    if (locked && !s_lock_page && !LOCK_FALLBACK) return;
    s_locked = locked;
    s_unlock_step = 0;
    ls_tui_invalidate();
}

bool ls_tui_locked(void) { return s_locked; }

/* A screen can ask for the tab strip to go, to give its picture the room
   (MAP with its controls hidden). Cleared on every screen switch. */
static bool s_bare;
static bool s_full, s_edges;
bool ls_tui_screen_is_bare(void) { return s_bare; }

void ls_tui_screen_set_bare(bool on)
{
    /* Full is bare already. A desk window draws its app full every frame and
       MAP asks for bare every frame: letting the two flip the flag threw the
       whole grid away 25 times a second. */
    if (s_bare == on || s_full) return;
    s_bare = on;
    ls_tui_invalidate();
}

/* Full: bare, and the status row goes too - the screen owns
   every cell (an immersive app). Cleared on every screen switch. */
bool ls_tui_screen_is_full(void) { return s_full; }
void ls_tui_screen_set_full(bool on)
{
    if (s_full == on && s_bare == on) return;
    s_full = on;
    s_bare = on;
    s_edges = false;
    ls_tui_invalidate();
}
void ls_tui_screen_keep_edges(void) { s_edges = s_full; }
bool ls_tui_screen_owns_edges(void) { return s_full && !s_edges; }
static int status_rows(void) { return s_full ? 0 : 1; }

static bool s_tabs_off;
void ls_tui_screen_hide_tabs(bool hide) { s_tabs_off = hide; }

/* The strip is for a board held upright with no drop-down to hold its names.
   Sideways the page has every row under the status one. */
static bool tabs_wanted(void)
{
    if (s_bare || s_tabs_off) return false;
#if LS_HAS_SLIDES && !defined(LS_SWIPE_TRIAL)
    if (ls_btn_deck_on()) return false;      /* they are keys on the STATUS sheet */
#endif
    return true;
}

static int tab_rows(void)
{
    /* Odd, so the strip HAS a middle row to sit a label on: a border, three
       interior rows and a border. */
    return tabs_wanted() && !ls_tui_is_wide() ? 5 : 0;
}

static const ls_tui_screen_t *s_screens[MAX_SCREENS];
static int  s_count;
/* Screens on the tab strip; see the header. 0 means all of them. */
static int  s_tab_count;

static int8_t s_tab_list[MAX_SCREENS];
static int    s_tab_list_n;

void ls_tui_screen_set_tab_count(int n)
{
    s_tab_count = n;
    s_tab_list_n = 0;               /* a count and a list are alternatives */
}

/* Which screens the strip offers, when it is not just the first few. */

/* Where a screen ended up in the register.

   Needed because the tab list is written in terms of screens and everything
   else in the interface is written in terms of apps, and the two are
   registered together but numbered separately. Looking the pointer up is
   exact; counting registrations by hand is the kind of thing that is right
   until somebody inserts a row. */
int ls_tui_screen_index_of(const ls_tui_screen_t *screen)
{
    if (!screen) return -1;
    for (int i = 0; i < s_count; i++) if (s_screens[i] == screen) return i;
    return -1;
}

void ls_tui_screen_set_tabs(const int *indices, int n)
{
    s_tab_list_n = 0;
    if (!indices) return;
    for (int i = 0; i < n && s_tab_list_n < MAX_SCREENS; i++) {
        if (indices[i] < 0 || indices[i] >= s_count) continue;
        s_tab_list[s_tab_list_n++] = (int8_t)indices[i];
    }
}

static int tab_count(void)
{
    if (s_tab_list_n > 0) return s_tab_list_n;
    if (s_tab_count <= 0 || s_tab_count > s_count) return s_count;
    return s_tab_count;
}

/* Strip position to screen index. The identity when there is no list, which
   is what keeps the "first n" behaviour exactly as it was. */
static int tab_screen(int slot)
{
    if (s_tab_list_n > 0)
        return (slot >= 0 && slot < s_tab_list_n) ? s_tab_list[slot] : 0;
    return slot;
}
int ls_tui_screen_tab(int slot) { return slot >= 0 && slot < tab_count() ? tab_screen(slot) : -1; }
static int  s_current;
/* A desk window's status bar shows up to 99 characters of the left text
   (an app's counts and its last word, a saved file's name); the handheld's
   own status row keeps its old 63-character cut. */
#define STATUS_GRID_MAX 63
static EXT_RAM_BSS_ATTR char s_status_left[100];
static char s_status_right[48];

/* Help is a router concern, not a screen. */

static bool s_help_open;
static int s_help_at, s_help_next;   /* the first row shown; where a tap goes on to, 0 to close */

/* Where each tab landed this frame, so a tap can be resolved back to a
   screen without recomputing the label widths and getting a different
   answer than the one on the glass. */
static int16_t s_tab_x0[MAX_SCREENS], s_tab_x1[MAX_SCREENS];

/* How much a rotation cost. */

static uint32_t s_rebuilds;
static uint32_t s_rebuild_ms;

void ls_tui_rebuild_note(uint32_t ms) { s_rebuilds++; s_rebuild_ms = ms; }
uint32_t ls_tui_rebuild_count(void)   { return s_rebuilds; }
uint32_t ls_tui_rebuild_ms(void)      { return s_rebuild_ms; }

int ls_tui_screen_register(const ls_tui_screen_t *screen)
{
    if (!screen || !screen->draw || s_count >= MAX_SCREENS) return -1;
    for (int i = 0; i < s_count; i++)
        if (s_screens[i] == screen) return i;
    s_screens[s_count] = screen;
    return s_count++;
}

int ls_tui_screen_count(void)   { return s_count; }
int ls_tui_screen_current(void) { return s_current; }
static bool s_hold_rotation;
void ls_tui_screen_hold_rotation(bool on) { s_hold_rotation = on; }
bool ls_tui_screen_holds_rotation(void)
{
    return s_hold_rotation || (s_screens[s_current] && s_screens[s_current]->hold_auto_rotation);
}
const char *ls_tui_screen_name(int index)
{
    if (index < 0 || index >= s_count || !s_screens[index]) return NULL;
    return s_screens[index]->name;
}

static bool (*s_dispatch_cb)(int);

void ls_tui_screen_set_dispatch_cb(bool (*cb)(int)) { s_dispatch_cb = cb; }

static ls_tui_transition_t s_trans[8];
static unsigned s_trans_next, s_trans_count;
static int s_trans_active = -1;
static int64_t s_trans_requested, s_trans_draw_started;
static bool s_trans_body;

static void transition_request(int index)
{
    TRANS_LOCK();
    /* The UI consuming a deferred console request must retain its timestamp. */
    if (s_trans_active < 0 || s_trans[s_trans_active].to != index) {
        s_trans_active = (int)s_trans_next;
        s_trans_next = (s_trans_next + 1) % 8;
        if (s_trans_count < 8) s_trans_count++;
        s_trans[s_trans_active] = (ls_tui_transition_t){.from=s_current, .to=index};
        s_trans_requested = esp_timer_get_time();
        s_trans_draw_started = 0;
        s_trans_body = false;
    }
    TRANS_UNLOCK();
}

int ls_tui_transitions(ls_tui_transition_t out[8])
{
    if (!out) return 0;
    TRANS_LOCK();
    int n = (int)s_trans_count;
    for (int i = 0; i < n; i++)
        out[i] = s_trans[(s_trans_next + 8 - s_trans_count + i) % 8];
    TRANS_UNLOCK();
    return n;
}

void ls_tui_transition_first(int screen, uint32_t *first_us, uint32_t *body_us)
{
    TRANS_LOCK();
    const ls_tui_transition_t *t = &s_trans[(s_trans_next + 7) % 8];
    if (s_trans_count && t->to == screen && t->frames) {
        *first_us = t->first_us;
        *body_us = t->complete ? t->last_us : 0;
    }
    TRANS_UNLOCK();
}

void ls_tui_transition_present(uint32_t present_us, int cells, uint32_t sync_us)
{
    TRANS_LOCK();
    if (s_trans_active >= 0 && s_trans[s_trans_active].to == s_current &&
        s_trans_draw_started) {
        ls_tui_transition_t *t = &s_trans[s_trans_active];
        const int64_t now = esp_timer_get_time();
        const uint32_t elapsed = (uint32_t)(now - s_trans_requested);
        const uint32_t frame_us = (uint32_t)(now - s_trans_draw_started);
        if (!t->frames) t->first_us = elapsed;
        t->frames++;
        t->last_us = elapsed;
        if (frame_us >= t->worst_us) {
            t->worst_us = frame_us;
            t->worst_cells = cells;
            t->worst_writeback_us = sync_us;
            t->worst_draw_us = frame_us > present_us ? frame_us - present_us : 0;
            t->worst_raster_us = present_us > sync_us ? present_us - sync_us : 0;
        }
        t->writeback_us += sync_us;
        t->complete = s_trans_body;
        if (t->complete) s_trans_active = -1;
        s_trans_draw_started = 0;
    }
    TRANS_UNLOCK();
}

#if LS_TUI_HAS_COMPACT
/* The desk's answer (desk/ls_desk.c); a build without a desk has none open. */
__attribute__((weak)) bool ls_desk_radio_app_open(void) { return false; }
#endif
/* A radio app has a desk window, in front or behind. */
static bool ls_tui_radio_window_open(void)
{
#if LS_TUI_HAS_COMPACT
    return ls_desk_radio_app_open();
#else
    return false;
#endif
}

static void (*s_moving)(const ls_tui_screen_t *to);
void ls_tui_screen_on_move(void (*fn)(const ls_tui_screen_t *to)) { s_moving = fn; }
/* Cell-only benches have no pixel layer. */
extern void ls_tui_release_layers(void) __attribute__((weak));

/* Outside memory for the next app, once this one has let go of its own
   (ls_psram_room.h). */
extern void ls_psram_open(int close_ms) __attribute__((weak));

extern void ls_rf_leave(void) __attribute__((weak));
extern void ls_wf_clear_hits(void) __attribute__((weak));
extern const ls_lap_status_t *ls_lap_status(void) __attribute__((weak));
extern bool cell_monitor_receiver_closing(void) __attribute__((weak));
static void entry_close(void);

bool ls_tui_screen_cell_back(void)
{
    const ls_tui_screen_t *s = ls_tui_screen_now();
    if (!s || !s->name) return false;
    if (!strcmp(s->name,"CELL WATCH")) return true;
    if (strcmp(s->name,"APP") || !ls_lap_status) return false;
    const ls_lap_status_t *app = ls_lap_status();
    return app && app->id && !strcmp(app->id,"towers");
}

static bool close_cell_menu(void)
{
    if (!ls_tui_screen_cell_back() ||
        (!ls_picker_active() && !ls_keyboard_active() && !ls_numpad_active())) return false;
    ls_opt_cancel();
    entry_close();
    if (ls_rf_leave) ls_rf_leave();
    return true;
}

static void entry_close(void)
{
    if (ls_keyboard_active()) ls_keyboard_close();
    if (ls_numpad_active()) ls_numpad_close();
    if (ls_picker_active()) ls_picker_close();
}

static int s_back_from = -1, s_back_to;
static bool s_came_back;
static bool s_back_now;                 /* nothing touched since: BACK skips the pages of that app */
bool ls_tui_screen_came_back(void) { return s_came_back; }
void ls_tui_screen_back_to(int from, int to) { s_back_from = from; s_back_to = to; s_back_now = true; }

LS_COLD void ls_tui_screen_show(int index)
{
    if (index < 0 || index >= s_count) return;
    if (index != s_current) transition_request(index);
    /* A console switch must not release a radio during draw. */
    if (s_dispatch_cb && s_dispatch_cb(index)) return;
    if (index == s_current) return;
    s_came_back = s_current == s_back_from && index == s_back_to;
    if (index != s_back_from) s_back_from = -1;
    if (ls_tui_touch_px(NULL,NULL,NULL,NULL,NULL)) ls_tui_touch_changed();
    ls_tui_touch_tray(false);
    if (ls_rf_leave) ls_rf_leave();
    if (s_moving) s_moving(s_screens[index]);
    s_bare = false;
    s_full = s_edges = false;
    s_hold_rotation = false;
    /* What was being typed or picked was the old screen's, and so is the code
       it would report to: the tabs, the drop-down, a routine or a notice can
       lead away from under an open keyboard. */
    entry_close();
    const ls_tui_screen_t *previous = s_screens[s_current];
    const bool diff_exit = previous && (previous->diff_switch || ls_tui_screen_cell_back());
    if (s_screens[s_current] && s_screens[s_current]->leave)
        s_screens[s_current]->leave();
    if (ls_tui_release_layers) ls_tui_release_layers();
    s_current = index;
    if (ls_psram_open) ls_psram_open(0);
    ls_btn_clear_hits();
    if (ls_wf_clear_hits) ls_wf_clear_hits();
    ls_btn_forget();


    /* The left status belongs to the screen, so it goes with it. */

    s_status_left[0] = 0;
    if (s_screens[s_current] && s_screens[s_current]->enter)
        s_screens[s_current]->enter();

    /* Ask for the receiver this screen needs, or for none. */

    const ls_tui_screen_t *now = s_screens[s_current];
    if (now && now->radio) ls_tui_radio_want(now->radio);
    /* Only a radio app on screen may keep the LoRa chip in the background.
       On the desk a radio app behind the front window is still open: MAP in
       front shows what it hears, so its receiver keeps the chip. */
    ls_tui_radio_screen((now && now->radio) || ls_tui_radio_window_open());
    /* Keep the pixel baseline between screens that render through cells.
       Clearing unchanged background cells is a large part of a full switch
       repaint, especially while P25 still consumes core/cache bandwidth. */
    if (!diff_exit || !now || !now->diff_switch)
        ls_tui_invalidate();
}

static volatile int s_show_later = -1;
void ls_tui_screen_show_later(int index)
{
    if (index >= 0 && index < s_count) s_show_later = index;
}
int ls_tui_screen_take_later(void)
{
    const int n = s_show_later;
    if (n < 0) return -1;
    s_show_later = -1;
    return s_locked || n >= s_count ? -1 : n;
}
void ls_tui_screen_next(void) { if (s_count) ls_tui_screen_show((s_current + 1) % s_count); }
void ls_tui_screen_prev(void) { if (s_count) ls_tui_screen_show((s_current + s_count - 1) % s_count); }

void ls_tui_status_set(const char *left, const char *right)
{
    if (left)  snprintf(s_status_left,  sizeof(s_status_left),  "%s", left);
    if (right) snprintf(s_status_right, sizeof(s_status_right), "%s", right);
}

bool ls_tui_keyboard_mode(void)
{
    return ls_keypad_present();
}

/* The surface the router last drew when it was not the grid (a desk
   window's client); zero, and the grid answers, otherwise. */
static int s_view_w, s_view_h;

bool ls_tui_is_wide(void)
{
    int cols = s_view_w, rows = s_view_h;
    if (cols <= 0 || rows <= 0) ls_tui_geometry(&cols, &rows, NULL, NULL);
    return cols > rows;
}

/* The size touch is resolved against: what was drawn last. */
static void drawn_size(int *cols, int *rows)
{
    *cols = s_view_w;
    *rows = s_view_h;
    if (*cols <= 0 || *rows <= 0) ls_tui_geometry(cols, rows, NULL, NULL);
}

const char *ls_tui_status_left(void) { return s_status_left; }

/* Desk mode: the router's own global keys off, and input hooks in front. */
static bool s_globals = true;
void ls_tui_router_set_globals(bool on) { s_globals = on; }
bool ls_tui_router_globals(void) { return s_globals; }
static bool (*s_key_hook)(ls_tk_t, char);
static bool (*s_touch_hook)(int, int);
static bool s_in_hook;
void ls_tui_router_set_hooks(bool (*key)(ls_tk_t key, char ch), bool (*touch)(int col, int row))
{
    s_key_hook = key;
    s_touch_hook = touch;
}

/* ------------------------------------------------------------------ chrome */

/* The battery, drawn as a battery. */

static void draw_battery(tui_surface *sf, tui_rect all, int x, uint8_t bar)
{
    ls_gauge_t g;
    if (!ls_gauge_get(&g) || !g.present) return;

    /* The percent is already filtered (ls_gauge_soc.h): down only on the
       cell, up only charging, so it is drawn as it comes. */

    /* Partial blocks used to expose black rectangular grounds in the cyan
       status band, just like the inverted help control beside the clock.
       On USB the blocks are blue: the colour says where the power is from. */
    const uint8_t hue = g.plugged ? (TUI_BLUE | TUI_BRIGHT) :
                        g.percent > 40 ? (TUI_GREEN | TUI_BRIGHT) :
                        g.percent > 15 ? (TUI_YELLOW | TUI_BRIGHT) :
                                         (TUI_RED | TUI_BRIGHT);
    const uint8_t fill = TUI_ATTR(hue, TUI_CYAN);

    tui_put_char(sf, all, x, 0, '[', bar);
    /* Two cells, four quadrants each, so eight steps across 0..100. The last
       one stays to the end: below 6 % the red is what must be seen. */
    int eighths = (g.percent * 8 + 50) / 100;
    if (eighths < 1) eighths = 1;
    for (int c = 0; c < 2; c++) {
        const int here = eighths - c * 4;
        char glyph;
        if (here >= 4)      glyph = LS_TUI_BLOCK_FULL;
        else if (here == 3) glyph = LS_TUI_QUAD(1, 0, 1, 1);
        else if (here == 2) glyph = LS_TUI_BLOCK_LEFT;
        else if (here == 1) glyph = LS_TUI_QUAD(1, 0, 0, 0);
        else                glyph = ' ';
        tui_put_char(sf, all, x + 1 + c, 0, glyph, glyph == ' ' ? bar : fill);
    }
    tui_put_char(sf, all, x + 3, 0, ']', bar);

    /* On the cell, the percent. Plugged in, what the charger is doing: a
       charging cell's voltage says little about its charge, so the blocks
       give the level and the words the state, never a 100 that is not. */
    char pct[8];
    if (g.full)          snprintf(pct, sizeof(pct), "FULL");
    else if (g.charging) snprintf(pct, sizeof(pct), "CHG");
    else if (g.plugged)  snprintf(pct, sizeof(pct), "USB");
    else                 snprintf(pct, sizeof(pct), "%u%%", (unsigned)g.percent);
    tui_put_str(sf, all, x + 4, 0, pct, bar);
}

/* Text and bar backgrounds share the rounded-corner safe span. */

static void status_span(int cols, int *x0, int *x1)
{
    const int pad = ls_tui_corner_pad(0);
    *x0 = pad;
    *x1 = cols - pad;
}

/* While an app listens the end of the row says so, inside the round corner and
   with air before it: the rest of the row moves over (status_place). */
#define MIC_W 7
static bool mic_on(void) { return ls_lap_mic_active && ls_lap_mic_active(); }
static void draw_mic(tui_surface *sf, int cols)
{
    int x0, x1;
    if (!mic_on()) return;
    status_span(cols, &x0, &x1);
    tui_put_str(sf, tui_surface_rect(sf), x1 > 6 ? x1 - 6 : 0, 0, "MIC ON", TUI_ATTR(TUI_WHITE, TUI_RED));
}

/* What the clock slot shows. Set by whoever knows the time; empty
   draws nothing, which is what the bench and a board with no clock get. */
static char s_status_clock[LS_TUI_CLOCK_W + 1];
const char *ls_tui_status_clock(void) { return s_status_clock; }

void ls_tui_status_set_clock(const char *text)
{
    if (!text) text = "";
    strncpy(s_status_clock, text, LS_TUI_CLOCK_W);
    s_status_clock[LS_TUI_CLOCK_W] = '\0';
}

/* The columns a camera hole takes out of rows [row, row + n): [*g0, *g1)
   is the hole plus one clear cell each side. False when it misses them. */
static bool hole_gap(int row, int n, int *g0, int *g1)
{
    tui_rect h;
    if (!ls_tui_cutout(&h) || h.y >= row + n || h.y + h.h <= row) return false;
    *g0 = h.x - 1;
    *g1 = h.x + h.w + 1;
    return true;
}

/* Pages whose first rows, or whose side, hold a picture or a table with no
   room beside the lens. They stay clear of it: upright they begin below it,
   sideways its own edge gives way. */
static bool page_keeps_clear(bool wide)
{
    static const char *const UPRIGHT[] = { "STORE", "LINK", "BRIDGE", "XLATE", "SWEEP", "DIGI", "MIX-RF", "PINS" };
    static const char *const SIDEWAYS[] = { "MUSIC", "RTL_TCP", "FREQS", "LAKE TV", "SET" };
    const char *const *list = wide ? SIDEWAYS : UPRIGHT;
    const int n = wide ? (int)(sizeof(SIDEWAYS) / sizeof(SIDEWAYS[0])) : (int)(sizeof(UPRIGHT) / sizeof(UPRIGHT[0]));
    const char *name = s_count && s_screens[s_current] ? s_screens[s_current]->name : NULL;
    for (int i = 0; name && i < n; i++) if (!strcmp(name, list[i])) return true;
    return false;
}

/* Where a sheet, a keypad or a banner goes over the page: with the lens at a
   side its keys keep both edges equally clear, and centred on the glass. */
static tui_rect over_area(int cols, tui_rect page)
{
    tui_rect h;
    if (s_view_w > 0 || !ls_tui_cutout(&h) || (h.x != 0 && h.x + h.w != cols)) return page;
    page.x = h.w;
    page.w = cols - 2 * h.w;
    return page;
}

/* The page: everything the status row and the tabs leave. Drawing, taps and
   HOME's preview share it. Words and keys pass either side of a camera in the
   glass (ls_tui_cutout_runaround, ls_lens_keys). A desk window has no lens. */
static tui_rect page_area(int cols, int rows)
{
    const int y = status_rows() + tab_rows();
    tui_rect area = tui_rect_make(0, y, cols, rows - y), hole;
    if (s_view_w > 0 || !ls_tui_cutout(&hole) || hole.y + hole.h <= y) return area;
    const bool left = hole.x == 0, right = hole.x + hole.w == cols;
    /* An installed app keeps the centred canvas it was made for. */
    if ((left || right) && s_count && s_screens[s_current] && s_screens[s_current]->name &&
        !strcmp(s_screens[s_current]->name, "APP")) return over_area(cols, area);
    /* Lines begin at the left edge, so a lens there has the page begin beside it. */
    if (!left && !page_keeps_clear(right)) return area;
    if (left) area.x = hole.w;
    if (left || right) area.w = cols - hole.w;
    else if (hole.y <= y) { area.y = hole.y + hole.h; area.h = rows - area.y; }
    return area;
}

#if defined(CONFIG_LS_LR2021_ONLY) && CONFIG_LS_LR2021_ONLY
static const char BRAND[] = "LAKESHARK LR";
#define BRAND_LEN ((int)sizeof(BRAND) - 1)
#elif defined(CONFIG_LS_TDP4_UNIVERSAL) && CONFIG_LS_TDP4_UNIVERSAL
/* Found at boot: "LAKESHARK LR" when an LR2021 answered (board/ls_profile.h).
   The row is laid out per frame, so it follows whichever it is. */
extern bool ls_profile_is_lr(void);
#define BRAND (ls_profile_is_lr() ? "LAKESHARK LR" : "LAKESHARK")
#define BRAND_LEN ((int)strlen(BRAND))
#else
static const char BRAND[] = "LAKESHARK";
#define BRAND_LEN ((int)sizeof(BRAND) - 1)
#endif

extern const char *ls_scr_mesh_tx_status(void) __attribute__((weak));

/* Where everything on the status row goes. */
/* What the bar calls this screen. The apps from the store share one, "APP":
   they go by their own names. */
static const char *s_title;
static const ls_tui_screen_t *s_title_of;
void ls_tui_screen_title(const char *word) { s_title = word; s_title_of = s_screens[s_current]; }
static const char *screen_says(void)
{
    const ls_tui_screen_t *s = s_screens[s_current];
    if (s_locked) return ls_tr("LOCKED");
    if (!s || !s->name) return "";
    const ls_app_t *app = strcmp(s->name, "APP") ? NULL : ls_app_current();
    if (app && app->screen == s && app->name && app->name[0] && strlen(app->name) <= 14) return ls_tr(app->name);
    return ls_tr(s_title && s_title_of == s ? s_title : s->name);
}

static ls_tui_status_layout_t status_place(int cols, int *x0, int *x1,
                                           int *batt_x)
{
    status_span(cols, x0, x1);
    const int batt_w = 9;
    const int lim = *x1 - (mic_on() ? MIC_W : 0);
    int right_edge = lim - 1, h0, h1;
    *batt_x = -1;
    if (ls_gauge_present() && !(mic_on() && hole_gap(0, 1, &h0, &h1) && lim - batt_w < h1 && lim > h0)) {
        *batt_x = lim - batt_w;
        right_edge = lim - batt_w - 1;
    }
    const char *name = screen_says();
    const int brand = BRAND_LEN, nl = (int)strlen(name);
    int ll = (int)strlen(s_status_left);
    if (ll > STATUS_GRID_MAX) ll = STATUS_GRID_MAX;
    const int rl = (int)strlen(s_status_right);

    /* Around the camera: clock to its left, the rest to its right,
       the way a phone lays its status bar around a punch hole. */
    int g0, g1;
    if (hole_gap(0, 1, &g0, &g1) && g0 - *x0 >= LS_TUI_HELP_W + 2 &&
        right_edge + 1 - g1 >= 4)
        return ls_tui_status_layout_split(*x0, g0, g1, right_edge + 1, brand,
                                          nl, ll, rl, s_status_left);
    ls_tui_status_layout_t l = ls_tui_status_layout_at(*x0, right_edge + 1 - *x0, brand, nl, ll, rl);
#if defined(LS_SWIPE_TRIAL)
    /* Over the bar that pulls it down, in the middle; what is only a name
       makes room for it, a warning or a count in its place does not. */
    if (ls_tui_bar_glass_on() && nl && l.name_x >= 0) {
        const int nx = (cols - nl) / 2, more = l.left_x < 0 ? 0 : 2 + (l.left_n ? l.left_n : ll);
        const int end = (l.right_x >= 0 && l.right_x < right_edge + 1 ? l.right_x : right_edge + 1) - more;
        const bool under = l.brand_x >= 0 && l.brand_x + brand >= nx;
        const bool said = (ls_scr_mesh_tx_status && ls_scr_mesh_tx_status()) || ls_notify_unread() > 0;
        if (nx + nl < end && nx > *x0 + LS_TUI_CLOCK_W && !(under && said)) {
            l.name_x = nx;
            if (more) l.left_x = nx + nl + 2;
            if (under) l.brand_x = -1;
        }
    }
#endif
    /* On the small square the words stand in the middle of the glass, or as
       near to it as the field on the right lets them. */
    if (cols < 50 && l.brand_x >= 0 && l.name_x > l.brand_x) {
        const int end = l.left_x >= 0 ? l.left_x + (l.left_n ? l.left_n : ll) : l.name_x + nl;
        const int middle = (cols - (l.name_x + nl - l.brand_x)) / 2;
        const int last = (l.right_x >= 0 ? l.right_x : right_edge + 1) - 2 - (end - l.brand_x);
        const int by = (middle < last ? middle : last) - l.brand_x;
        if (by > 0) {
            l.brand_x += by;
            l.name_x += by;
            if (l.left_x >= 0) l.left_x += by;
        }
    }
    return l;
}


/* Sideways with no drop-down the wordmark is the way HOME, and says so. The
   last column that goes there, -1 when nothing does. */
static int s_home_x1 = -1;

static void draw_status(tui_surface *sf, int cols)
{
    const uint8_t bar = TUI_ATTR(TUI_BLACK, TUI_CYAN);
    tui_rect all = tui_surface_rect(sf);
    /* The whole row in the bar's colour, end caps included. The caps are
       outside the corner arc, so nothing shows them, but a cell drawn black
       is blitted black: on a full redraw that is long before paint_bar_ends
       runs, and the glass scans out black boxes at both ends until it does. */
    tui_fill(sf, tui_rect_make(0, 0, cols, 1), ' ', bar);

    int x0, x1, batt_x;
    const ls_tui_status_layout_t l = status_place(cols, &x0, &x1, &batt_x);
    tui_fill(sf, tui_rect_make(x0, 0, x1-x0, 1), ' ', bar);
    if (batt_x >= 0) draw_battery(sf, all, batt_x, bar);

    const char *name = screen_says();

    /* The clock uses the status band's own colours. */
    if (l.clock_x >= 0 && s_status_clock[0])
        tui_put_str(sf, all, l.clock_x, 0, s_status_clock, bar);

    const bool home = tabs_wanted() && ls_tui_is_wide() && !s_locked && s_current != tab_screen(0);
    s_home_x1 = !home ? -1 : l.brand_x >= 0 ? l.brand_x + BRAND_LEN : x0 + 12;
    if (l.brand_x >= 0) tui_put_str(sf, all, l.brand_x, 0, home ? "< HOME" : BRAND, bar);
    if (l.name_x  >= 0) tui_put_str(sf, all, l.name_x,  0, name, bar);
    if (l.left_x  >= 0)
        tui_put_str(sf, tui_rect_make(l.left_x, 0, l.left_n ? l.left_n : STATUS_GRID_MAX, 1),
                    l.left_x, 0, s_status_left, bar);
    if (l.right_x >= 0) tui_put_str(sf, all, l.right_x, 0, s_status_right, bar);

    const char *mesh_tx = ls_scr_mesh_tx_status ? ls_tr(ls_scr_mesh_tx_status()) : NULL;

    /* The unread count, and it outlives the banner. */

    const int unread = ls_notify_unread();
    char warn[16], badge[16];
    ls_tui_status_brand(mesh_tx, unread, BRAND_LEN, warn, sizeof(warn), badge, sizeof(badge));
    if ((warn[0] || badge[0]) && l.brand_x >= 0) {
        tui_fill(sf, tui_rect_make(l.brand_x, 0, BRAND_LEN, 1), ' ', bar);
        int x = l.brand_x;
        if (warn[0]) {
            tui_put_str(sf, all, x, 0, warn, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
            x += (int)strlen(warn) + 1;
        }
        if (badge[0]) {
            const bool inv = ls_notify_badge_inverted();
            tui_put_str(sf, all, x, 0, badge,
                        inv ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)
                            : TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
        }
    }

    draw_mic(sf, cols);
}

/* The tab strip doubles as the touch target row in portrait, which is why the
   app number is drawn: a finger has nothing else to aim at, and the number is
   also the function key, so the two input methods teach each other. */
/* The strip is made of the same thing every other control is. */

static void tab_box(tui_surface *sf, tui_rect r, bool on,
                    const char *num, const char *name)
{
    if (r.w < 2 || r.h < 1) return;

    const uint8_t hue = on ? (TUI_GREEN | TUI_BRIGHT) : TUI_CYAN;
    /* The number stays white in both states: it is the function key and the
       touch target, and the green is already saying which one is live. */
    const uint8_t face = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);

    const uint8_t sub = TUI_ATTR(TUI_WHITE, TUI_BLACK);

    ls_panel_box(sf, r, NULL, hue);
    tui_rect f = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    if (f.w <= 0 || f.h <= 0) {
        /* A one or two row strip has no interior. Landscape is that strip,
           and there the name alone on a plain ground is the whole control. */
        if (name && r.w > 2)
            tui_put_str(sf, tui_surface_rect(sf),
                        r.x + (r.w - (int)strlen(name)) / 2, r.y, name, face);
        return;
    }

    ls_fill_dither(sf, f, on ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);

    /* The number and the name, centred together. The number is the function
       key AND the touch target, so it is the part that survives a narrow
       grid; the name is the convenience. */
    /* Centred over what is actually DRAWN. Portrait is touch-first and
       passes no number at all, but the empty line still counted towards the
       block, so the name was laid out as the SECOND of two lines and came
       out a row low - against the bottom border on every tab. A line nobody
       can see takes no space. */
    const bool numbered = (num && num[0]);
    const bool named = (name && name[0] && f.w >= 4 &&
                        (!numbered || f.h >= 2));
    const int lines = (numbered ? 1 : 0) + (named ? 1 : 0);
    if (!lines) return;
    int ly = f.y + (f.h - lines) / 2;
    if (numbered) ls_dither_label(sf, f, ly++ - f.y, num, face);
    if (named)    ls_dither_label(sf, f, ly   - f.y, name, sub);
}

static void draw_tabs(tui_surface *sf, int cols, int row, int height)
{
    const int ntab = tab_count();

    if (ntab > 0) {
        /* The two lines sit in the middle of the tab, not at its top.

           Portrait gives this strip four rows and it drew the number on the
           first and the name on the second, leaving two rows of coloured
           nothing underneath every tab. That is the same fault as the home
           tiles and the same fault the button bar had: the target grew and
           what is written on it stayed where it was. Anything filled and
           taller than its text centres now. */
        /* Neighbouring tabs SHARE their border column, the way the
           quick controls do. Drawn a column apart the seam reads as "| |",
           which looks like a gap that means something and does not. */
        const int step = (cols - 1) / ntab;
        /* A camera hole in the strip splits it: half the tabs either side,
           an empty slot for the hole between them. */
        /* Off the stack: sized for the whole directory, and the screen task
           has little to spare under the deepest screens (FM's scanner hung
           the board when these grew with LS_TUI_MAX_SCREENS). */
        static EXT_RAM_BSS_ATTR int sx[LS_TUI_MAX_SCREENS], sw[LS_TUI_MAX_SCREENS];
        int g0, g1;
        const bool split = ntab <= LS_TUI_MAX_SCREENS &&
                           hole_gap(row, height, &g0, &g1) &&
                           ls_tui_tab_split(cols, ntab, g0, g1, sx, sw);
        for (int i = 0; i < ntab; i++) {
            const int x0 = split ? sx[i] : i * step;
            const int w = split ? sw[i] : (i == ntab - 1) ? cols - x0 : step + 1;
            const int scr = tab_screen(i);

            char label[8];
            snprintf(label,sizeof(label),"%s",""); /* Portrait is touch-first, independent of attached keyboard. */
            char nm[10];
            snprintf(nm, sizeof(nm), "%.*s", (w > 3) ? w - 3 : 1,
                     ls_tr(s_screens[scr]->name));

            tab_box(sf, tui_rect_make(x0, row, w, height),
                    scr == s_current, label, nm);

            s_tab_x0[i] = (int16_t)x0;
            /* A shared border belongs to the tab on its right; the last tab
               of a side keeps its own. */
            const bool side_end = split && (i == ntab / 2 - 1);
            s_tab_x1[i] = (int16_t)((i == ntab - 1 || side_end) ? x0 + w - 1
                                                                : x0 + w - 2);
        }
    }
}

/* The [?] overlay. It used to print the same nine global keys in every app,
   which told an operator standing in front of an unfamiliar screen nothing
   about the screen they were standing in front of. It now leads with that
   app's own contract - what it is for, its keys, what it keeps and what it
   does with a position - and puts the global keys underneath, where they are
   still true but no longer the whole answer. See ls_app_doc_t. */

#define HELP_ROWS_MAX 48
#define HELP_LBL_MAX  14
#define HELP_VAL_MAX  64

static int help_row(char lbl[][HELP_LBL_MAX], char val[][HELP_VAL_MAX],
                    uint8_t *ind, int n, const char *l, const char *v,
                    uint8_t indent)
{
    if (n >= HELP_ROWS_MAX) return n;
    snprintf(lbl[n], HELP_LBL_MAX, "%s", l ? l : "");
    snprintf(val[n], HELP_VAL_MAX, "%s", v ? v : "");
    ind[n] = indent;
    return n + 1;
}

/* Wrapped text under an optional label. Continuation lines carry no label but
   keep the indent, so the value column stays a column instead of the second
   line starting back at the frame. */
LS_COLD static int help_wrapped(char lbl[][HELP_LBL_MAX], char val[][HELP_VAL_MAX],
                        uint8_t *ind, int n, const char *l, const char *text,
                        int width, uint8_t indent)
{
    if (!text || !text[0]) return n;
    if (width < 8) width = 8;
    char lines[8][HELP_VAL_MAX];
    const int got = ls_wrap_text(text, width, lines[0], HELP_VAL_MAX, 8);
    for (int i = 0; i < got; i++)
        n = help_row(lbl, val, ind, n, i == 0 ? l : "", lines[i], indent);
    return n;
}

static const char *records_word(ls_app_records_t r)
{
    switch (r) {
    case LS_APP_RECORDS_MANUAL:    return "on request";
    case LS_APP_RECORDS_AUTOMATIC: return "as it goes";
    default:                       return "nothing";
    }
}

static const char *gps_word(ls_app_gps_t g)
{
    switch (g) {
    case LS_APP_GPS_STAMPS:    return "stamps";
    case LS_APP_GPS_NAVIGATES: return "navigates";
    default:                   return "unused";
    }
}

static void draw_help(tui_surface *sf, int cols, int rows)
{
    tui_rect all = tui_surface_rect(sf);
    const uint8_t frame = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    const uint8_t key   = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t text  = TUI_ATTR(TUI_WHITE, TUI_BLACK);

    const ls_app_t     *app = ls_app_current();
    const ls_app_doc_t *doc = app ? app->doc : NULL;

    int w = cols - 4;
    if (w > 52) w = 52;
    if (w < 20) w = cols;
    const int lblw = 12;
    const int wrapw = w - 4 - lblw;

    EXT_RAM_BSS_ATTR static char    lbl[HELP_ROWS_MAX][HELP_LBL_MAX];
    EXT_RAM_BSS_ATTR static char    val[HELP_ROWS_MAX][HELP_VAL_MAX];
    static uint8_t ind[HELP_ROWS_MAX];
    int n = 0;

    if (doc) {
        /* doc fields may be LS_TXT tags (ls_textpack.h) */
        n = help_wrapped(lbl, val, ind, n, "", ls_text_str(doc->purpose), w - 4, 0);
        n = help_row(lbl, val, ind, n, "", "", 0);
        /* The screen's own hint line, not a second copy of it. */
        const char *keys = doc->keys ? ls_text_str(doc->keys)
                                     : app->screen ? app->screen->hint : NULL;
        if (ls_tui_keys_shown() && keys && keys[0]) {
            n = help_wrapped(lbl, val, ind, n, "KEYS", keys,
                             wrapw, (uint8_t)lblw);
            n = help_row(lbl, val, ind, n, "", "", 0);
        }
        /* Wide enough for the longest word plus its note. HELP_VAL_MAX is the
           width of one WRAPPED line, not of the sentence being wrapped -
           composing into a row-sized buffer truncated every note mid-word. */
        char line[240];
        snprintf(line, sizeof(line), "%s - %s", records_word(doc->records),
                 doc->records == LS_APP_RECORDS_NOTHING
                     ? "this one is for looking at"
                     : ls_text_str(doc->record_note));
        n = help_wrapped(lbl, val, ind, n, "KEEPS", line, wrapw, (uint8_t)lblw);
        snprintf(line, sizeof(line), "%s - %s", gps_word(doc->gps),
                 doc->gps == LS_APP_GPS_UNUSED ? "not needed here"
                                               : ls_text_str(doc->gps_note));
        n = help_wrapped(lbl, val, ind, n, "GPS", line, wrapw, (uint8_t)lblw);
        n = help_row(lbl, val, ind, n, "", "", 0);
    }

    /* Global keys last: still true everywhere, no longer the only thing said. */
    static const char *const K[][2] = {
        { "F1..F4",   "HOME  MESH  RADIOS  SETTINGS" },
        { "TAB",      "next page in this app" },
        { "SHIFT TAB","previous page" },
        { "UP DOWN",  "move the selection" },
        { "ENTER",    "act on the selection" },
        { "ESC",      "back, or close this" },
        { "F8",       "keyboard light on or off" },
        { "F9",       "next colour theme" },
        { "F10",      "this list" },
        { "F11",      "rotate the screen" },
    };
    static const char *const HAND[][2] = {
        { "TAP",      "act on what is under it" },
        { "TAP HERE", "close this" },
    };
#if LS_HAS_SLIDES
    static const char *const EDGES[][2] = {
#if !defined(LS_SWIPE_TRIAL)
        { "FROM LEFT",  "back" },
        { "FROM RIGHT", "your pick (set at the top)" },
#endif
        { "FROM BELOW", "this app's own keys" },
        { "FROM ABOVE", "HOME, MESH, volume, light" },
        { "ON HOME",    "sideways turns the page" },
    };
    for (unsigned i = 0; ls_btn_deck_on() && i < sizeof(EDGES) / sizeof(EDGES[0]); i++)
        n = help_row(lbl, val, ind, n, EDGES[i][0], EDGES[i][1], (uint8_t)lblw);
#endif
    for (unsigned i = 0; !ls_tui_keys_shown() && i < sizeof(HAND) / sizeof(HAND[0]); i++)
        n = help_row(lbl, val, ind, n, HAND[i][0], HAND[i][1], (uint8_t)lblw);
    for (unsigned i = 0; ls_tui_keys_shown() && i < sizeof(K) / sizeof(K[0]); i++)
        n = help_row(lbl, val, ind, n, K[i][0], K[i][1], (uint8_t)lblw);

    /* Height is the content, clipped to the glass. The app's own answer is
       first, so a short screen loses global keys the operator can press F10
       from anywhere to see, not the part that is only here. */
    if (s_help_at >= n) s_help_at = 0;
    const int left = n - s_help_at;
    int h = left + 3;
    if (h > rows - 2) h = rows - 2;
    int body = h - 3;
    if (body < 1) body = 1;
    const bool clipped = body < left;
    if (clipped && body > 1) body--;   /* room for the "more" line */
    /* A finger reads on; with keys, F10 is anywhere and the rest is known. */
    s_help_next = clipped && !ls_tui_keys_shown() ? s_help_at + body : 0;

    const int x = (cols - w) / 2;
    const int y = (rows - h) / 2;
    tui_fill(sf, tui_rect_make(x, y, w, h), ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    tui_box(sf, tui_rect_make(x, y, w, h), app && app->name ? app->name : "HELP",
            frame);

    for (int i = 0; i < body && i < left; i++) {
        const int at = s_help_at + i;
        if (lbl[at][0]) tui_put_str(sf, all, x + 2, y + 2 + i, lbl[at], key);
        tui_put_str(sf, all, x + 2 + ind[at], y + 2 + i, val[at], text);
    }
    if (clipped)
        tui_put_str(sf, all, x + 2, y + h - 2, ls_tr(LS_KEYS("F10 again for the global keys", "Tap for more")),
                    text);
}

static void pocket_draw(tui_surface *sf, int cols, tui_rect area);

static struct { uint32_t seq; int axis; bool ready; } list_drag;
static void draw_list_panel(tui_surface *sf,tui_rect r)
{
    int x0=0,y0=0,x=0,y=0,ch=0,cw=0;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    const uint32_t seq=ls_tui_touch_drags(&x0,&y0,&x,&y);
    const bool lift=list_drag.ready && seq!=list_drag.seq;
    list_drag.ready=true;
    list_drag.seq=seq;
    const bool down=!lift && ls_tui_touch_px(&x,&y,&x0,&y0,NULL);
    const int top=ls_picker_tray_top();
    ls_tui_touch_tray(true);
    if ((down || lift) && cw>0 && ch>0 && top>=0 && y0>=top*ch) {
        const int dx=x-x0, dy=y-y0;
        if (!list_drag.axis) {
            if (abs(dx)>=14 && abs(dx)>abs(dy)) list_drag.axis=1;
            else if (dy>=10 && dy>abs(dx)) list_drag.axis=2;
        }
        if (list_drag.axis) ls_tui_touch_claim();
        if (list_drag.axis==1 && lift && abs(dx)>=14) ls_picker_swipe(dx,0);
        if (list_drag.axis==2) ls_picker_pull(dy,x,lift,ch);
    }
    if (!down) list_drag.axis=0;
    ls_picker_panel(sf,r);
}

void ls_tui_router_draw(tui_surface *sf)
{
    if (!sf || !s_count) return;
    ls_tui_touch_tray(false);
    {                                   /* asked from inside the last frame's screen: now it has returned */
        const int n = ls_tui_screen_take_later();
        if (n >= 0) ls_tui_screen_show(n);
    }
    TRANS_LOCK();
    if (s_trans_active >= 0) {
        s_trans_draw_started = esp_timer_get_time();
        s_trans_body = false;
    }
    TRANS_UNLOCK();
#if defined(ESP_PLATFORM) && LS_HAS_CARTOCORE
    extern bool ls_cartocore_draw(tui_surface *sf);
    if (ls_cartocore_draw(sf)) return;
#endif
    ls_trail(LS_TRAIL_TUI, s_screens[s_current] && s_screens[s_current]->name ? s_screens[s_current]->name : "?");
    /* Laid out from the surface drawn into, not the grid: the desk runs the
       router in a window's own surface. Only the grid has a camera hole. */
    const int cols = sf->w, rows = sf->h;
    int grid_cols = 0, grid_rows = 0;
    ls_tui_geometry(&grid_cols, &grid_rows, NULL, NULL);
    const bool on_grid = cols == grid_cols && rows == grid_rows;
    /* Drawn on the grid, or outside the desk, the grid answers as it always
       did; in a desk window (globals off) the window's surface does. */
    s_view_w = on_grid || s_globals ? 0 : cols;
    s_view_h = on_grid || s_globals ? 0 : rows;

    const int th = tab_rows();

    ls_route_live_poll();
    ls_notify_poll(s_current);

    tui_frame_begin(sf);
    ls_btn_clear_hits();
    if (ls_wf_clear_hits) ls_wf_clear_hits();
    if (s_locked) {
        const uint8_t ink = TUI_ATTR(TUI_WHITE, TUI_BLACK);
        tui_rect all = tui_surface_rect(sf);
        tui_fill(sf, all, ' ', ink);
        draw_status(sf, cols);
        tui_rect hole;
        if (s_lock_page && s_lock_page->draw)
            s_lock_page->draw(sf, tui_rect_make(0, 1, cols, rows - 1));
#if LOCK_FALLBACK
        else {
        int x = cols > 38 ? (cols - 38) / 2 : 1;
        tui_put_str(sf, all, x, rows / 2 - 3, ls_tr("LAKESHARK / SCREEN LOCKED"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, all, x, rows / 2 - 1, ls_tr("Receivers continue running"), ink);
        tui_put_str(sf, all, x, rows / 2 + 1,
                    s_unlock_step ? ls_tr("2. Tap RIGHT half to unlock") : ls_tr("1. Tap LEFT half to begin"), ink);
        tui_put_str(sf, all, x, rows / 2 + 3, ls_tr("Keyboard: LEFT then RIGHT"), ink);
        }
#endif
        if (on_grid && ls_tui_cutout(&hole)) ls_tui_cutout_runaround(sf, hole);
        return;
    }
    const int sr = status_rows();
    if (sr) draw_status(sf, cols);
    if (th) draw_tabs(sf, cols, 1, th);

    tui_rect area = tui_rect_make(0, sr + th, cols, rows - sr - th);

    /* The opening animation draws instead of the screen, not over it.
       A screen half-visible behind an animation is worse than either, and
       drawing both doubles the cells the diff has to push in the one frame
       where something is already moving. */
    const ls_tui_screen_t *app=s_screens[s_current];
    if (ls_anim_active() && app && (s_current==0 || app->radio || ls_tui_screen_cell_back()) &&
        cell_monitor_receiver_closing && cell_monitor_receiver_closing()) ls_anim_cancel();
    tui_rect hole;
    const bool has_hole = on_grid && ls_tui_cutout(&hole);
    if (area.h > 0 && ls_anim_draw(sf, area)) {
        if (has_hole) ls_tui_cutout_runaround(sf, hole);
        return;
    }

    /* A live view must keep pumping even if an older options descriptor
       says it can skip its draw. */
    /* Lay out the app and its overlays in the same unobstructed rectangle.
       Masking after draw can erase part of a label or its touch target. */
    if (has_hole) area = page_area(cols, rows);
    const tui_rect over = has_hole ? over_area(cols, area) : area;
    const bool panel=ls_picker_active() && !ls_tui_compact() && area.h>=14;
    tui_rect list=over;
    if (panel) {
        const int h=(area.y+area.h)/2;   /* the lower half of the glass */
        list.y+=area.h-h;
        list.h=h;
        const int top=ls_picker_tray_top();
        ls_tui_touch_limit(top>=0?top:list.y);
    }
    if ((panel || !ls_opt_covers_screen()) && area.h>0 && app && app->draw) app->draw(sf,area);
    if (panel) ls_tui_touch_limit(0);

    if (s_help_open) draw_help(sf, cols, rows);
    /* No page shows at the ends of what goes over it. */
    if (over.w < area.w && (ls_picker_active() || ls_numpad_active() || ls_keyboard_active())) {
        int from = ls_picker_active() ? ls_picker_tray_top() : area.y;
        if (from < 0) from = ls_numpad_active() || ls_keyboard_active() ? area.y : list.y;
        const tui_rect rest = tui_rect_make(0, from, cols, area.y + area.h - from);
        tui_fill(sf, tui_rect_make(0, rest.y, over.x, rest.h), ' ', TUI_DEFAULT_ATTR);
        tui_fill(sf, tui_rect_make(over.x + over.w, rest.y, cols - over.x - over.w, rest.h), ' ', TUI_DEFAULT_ATTR);
    }
    /* After the screen, which is what an OPTIONS row reads its value from,
       and before the overlays, one of which it may open again. */
    ls_opt_poll();
    /* The keypad is drawn last and over the screen's own area, not
       over the chrome: the tab strip stays readable so it is obvious which
       app is being tuned, and the status row keeps saying what the radio is
       doing while a new frequency is typed into it. */
    if (ls_numpad_active()) ls_numpad_draw(sf, over);
    /* The text keyboard, over the screen's own area for the same
       reasons as the number pad: the tab strip stays readable so it is
       obvious which app is being typed into, and the status row keeps
       saying what the radios are doing while a message is written. */
    if (ls_keyboard_active()) ls_keyboard_draw(sf, over);
    /* The place list, over the screen's own area for the same
       reason: the tab strip stays readable so it is obvious which app is
       being driven, and the status row keeps saying what the radios are
       doing while somebody chooses where to go. */
    if (ls_picker_active()) {
        if (ls_tui_compact()) ls_picker_panel(sf,area);
        else {
            /* The draw or poll above may itself have opened a picker. */
            if (!panel) {
                list.h=area.h/2;
                list.y=area.y+area.h-list.h;
            }
            draw_list_panel(sf,list);
        }
    } else {
        list_drag.ready=false;
        list_drag.axis=0;
    }
    /* The banner over everything, including the overlays: a message
       that arrives while somebody is typing one is still a message, and the
       overlays are the screens people spend the longest on. */
    if (area.h > 0) ls_notify_draw(sf, over);
    pocket_draw(sf, cols, area);
    TRANS_LOCK();
    if (s_trans_active >= 0) s_trans_body = true;
    TRANS_UNLOCK();
    draw_mic(sf, cols);
    /* Last, over everything: nothing is drawn where the glass has a hole. */
    if (has_hole) ls_tui_cutout_runaround(sf, hole);
}

static void (*s_rotate_cb)(void);

void ls_tui_screen_set_rotate_cb(void (*cb)(void)) { s_rotate_cb = cb; }

static void (*s_keylight_cb)(void);
void ls_tui_screen_set_keylight_cb(void (*cb)(void)) { s_keylight_cb = cb; }

static void (*s_regrid_cb)(void);
void ls_tui_screen_set_regrid_cb(void (*cb)(void)) { s_regrid_cb = cb; }
void ls_tui_screen_request_regrid(void) { if (s_regrid_cb) s_regrid_cb(); }
bool ls_tui_screen_can_regrid(void) { return s_regrid_cb != NULL; }

/* A tap that did something should be felt. */

static void (*s_tap_cb)(void);
void ls_tui_set_tap_cb(void (*cb)(void)) { s_tap_cb = cb; }

static bool router_touch_dispatch(int col, int row);

/* ------------------------------------------------------------ pocket lock */

/* The finger as it is, lock or no lock (ls_tui_touch.c); weak: some bench
   programs have no touch layer. */
extern bool ls_tui_touch_held_raw(int *sc, int *sr, int *c, int *r) __attribute__((weak));
#define PK_ARM_MS  4000u        /* how long the UNLOCK key waits */
#define PK_HOLD_MS 900u         /* holding the status row this long locks */
static bool s_pocket, s_pk_eat_tap;
static uint32_t s_pk_arm, s_pk_miss, s_pk_hold0, s_pk_last, s_pk_auto, s_pk_since;
/* A full-screen (immersive) app hides the status row and the board's close
   key, so a card app with no way out of a page traps the board (11-25:
   FISHNOID's "rotate to landscape" page takes no touch). Holding the
   top-right corner this long always goes HOME. Pocket lock keeps row 0's
   middle; the corners are outside it. */
#define EX_HOLD_MS 1500u
static uint32_t s_ex_hold0;
static bool s_ex_eat_tap;   /* the lift of the hold that went HOME: not a tap on HOME (SET sits under it) */
static uint8_t s_pk_spot;
static tui_rect s_pk_key, s_pk_area;

static uint32_t pk_now(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
bool ls_tui_pocket_locked(void) { return s_pocket; }
void ls_tui_pocket_set(bool on)
{
    if (on == s_pocket) return;
    s_pocket = on;
    s_pk_arm = 0;
    s_pk_last = pk_now();
    s_pk_since = on ? (s_pk_last ? s_pk_last : 1) : 0;
}
void ls_tui_pocket_say(void)
{
    if (!s_pocket) return;
    s_pk_arm = 0;
    s_pk_since = pk_now();
    if (!s_pk_since) s_pk_since = 1;
}
void ls_tui_pocket_auto(uint32_t ms) { s_pk_auto = ms; s_pk_last = pk_now(); }

/* A tap while locked: the first shows the key in another quarter of the
   screen than the finger is on; a tap on the key unlocks; a miss hides it,
   and a pocket's next bump within a second shows nothing. */
static void pocket_tap(int col, int row)
{
    const uint32_t now = pk_now();
    if (s_pk_eat_tap) { s_pk_eat_tap = false; return; }    /* the lift of the hold that locked */
    const bool armed = s_pk_arm && now - s_pk_arm < PK_ARM_MS;
    if (armed) {
        const tui_rect k = s_pk_key;
        if (k.h > 0 && col >= k.x && col < k.x + k.w && row >= k.y && row < k.y + k.h) ls_tui_pocket_set(false);
        else { s_pk_arm = 0; s_pk_miss = now; }
        return;
    }
    if (s_pk_miss && now - s_pk_miss < 1000) return;
    const tui_rect a = s_pk_area;
    const int q = (col >= a.x + a.w / 2 ? 1 : 0) | (row >= a.y + a.h / 2 ? 2 : 0);
    s_pk_spot = (uint8_t)((q + 1 + now % 3) % 4);
    s_pk_arm = now ? now : 1;
}

static void pocket_draw(tui_surface *sf, int cols, tui_rect area)
{
    const uint32_t now = pk_now();
    tui_rect all = tui_surface_rect(sf);
    s_pk_area = area;
    /* Row 0: the status row, or a full-screen app's own title row. Away
       from the rounded corners either way. */
    int x0 = cols / 8, x1 = cols - cols / 8;
    if (status_rows()) status_span(cols, &x0, &x1);
    if (s_full && !s_pocket && !s_locked && ls_tui_touch_held_raw) {
        int sc, sr, c, r;
        /* rows 0-2: row 0 alone is a thin target under the rounded corner */
        if (ls_tui_touch_held_raw(&sc, &sr, &c, &r) && sr <= 2 && c >= x1) {
            if (!s_ex_hold0) s_ex_hold0 = now ? now : 1;
            const uint32_t held = now - s_ex_hold0;
            if (held >= 300) {              /* a tap is the app's own */
                static const char say[] = "HOME";
                const int w = cols - x1, lit = (int)((uint64_t)w * held / EX_HOLD_MS);
                for (int i = 0; i < w; i++) {
                    const int si = i - (w - 4) / 2;
                    const char ch = si >= 0 && si < 4 ? say[si] : '=';
                    tui_put_char(sf, all, x1 + i, 0, ch,
                                 i < lit ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED) : TUI_ATTR(TUI_BLACK, TUI_CYAN));
                }
            }
            if (held >= EX_HOLD_MS) { s_ex_hold0 = 0; s_ex_eat_tap = true; ls_tui_screen_show_later(0); }
            return;
        }
        s_ex_hold0 = 0;
    }
    /* Holding the status row locks: the row fills as the finger stays. Not in
       a full-screen app: its row 0 is the app's (a game's play area); CTRL+L
       still locks there. */
    if (!s_full && !s_pocket && !s_locked && ls_tui_touch_held_raw) {
        int sc, sr, c, r;
        if (ls_tui_touch_held_raw(&sc, &sr, &c, &r) && sr == 0 && r == 0) {
            if (!s_pk_hold0) s_pk_hold0 = now ? now : 1;
            const uint32_t held = now - s_pk_hold0;
            if (held < 250) return;         /* a quick tap on row 0 shows nothing */
            const int span = x1 - x0;
            int w = (int)((uint64_t)span * held / PK_HOLD_MS);
            if (w > span) w = span;
            static const char say[] = " HOLD TO LOCK ";
            const int sl = (int)sizeof(say) - 1;
            for (int i = 0; i < span; i++) {
                const int si = i - (span - sl) / 2;
                const char ch = si >= 0 && si < sl ? say[si] : i < w ? '=' : '-';
                tui_put_char(sf, all, x0 + i, 0, ch,
                             i < w ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED) : TUI_ATTR(TUI_BLACK, TUI_CYAN));
            }
            if (held >= PK_HOLD_MS) { ls_tui_pocket_set(true); s_pk_eat_tap = true; }
        } else s_pk_hold0 = 0;
    }
    if (!s_pocket && !s_locked && s_pk_auto && now - s_pk_last > s_pk_auto) ls_tui_pocket_set(true);
    if (!s_pocket) return;

    /* The status row says it, over the app's name: the app stays in view. */
    {
        static const char badge[] = " )( POCKET LOCK )( ";
        const int bl = (int)sizeof(badge) - 1;
        const int bx = x0 + ((x1 - x0) - bl) / 2;
        /* the whole row in the lock's red, the words in the middle */
        /* the clock and the battery stay readable either side */
        int fw = bl + 16;
        if (fw > x1 - x0) fw = x1 - x0;
        tui_fill(sf, tui_rect_make(x0 + ((x1 - x0) - fw) / 2, 0, fw, 1), '-', TUI_ATTR(TUI_RED, TUI_RED));
        if (bx >= x0) tui_put_str(sf, all, bx, 0, badge, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
    }
    const bool armed = s_pk_arm && now - s_pk_arm < PK_ARM_MS;
    /* Just locked: say how to get out, for a moment. */
    if (s_pk_since && now - s_pk_since < 1600 && !armed && area.w >= 26 && area.h >= 7) {
        const int w = 26, h = 5, x = area.x + (area.w - w) / 2, y = area.y + (area.h - h) / 2;
        tui_fill(sf, tui_rect_make(x, y, w, h), ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        ls_rframe(sf, all, tui_rect_make(x, y, w, h), '-', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, all, x + (w - 12) / 2, y + 1, "TOUCH LOCKED", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, all, x + (w - 20) / 2, y + 3, "tap, then tap UNLOCK", TUI_ATTR(TUI_WHITE, TUI_BLACK));
    }
    /* Armed: the key, with the time it has left as a shrinking fuse. */
    s_pk_key = tui_rect_make(0, 0, 0, 0);
    if (!armed) return;
    int kw = area.w / 2 - 2, kh = area.h / 5;
    if (kw > 22) kw = 22;
    if (kh > 7) kh = 7;
    if (kw < 12 || kh < 3) { kw = area.w - 2; kh = 3; }
    const int qx = (s_pk_spot & 1) ? area.x + area.w * 3 / 4 : area.x + area.w / 4;
    const int qy = (s_pk_spot & 2) ? area.y + area.h * 3 / 4 : area.y + area.h / 4;
    int kx = qx - kw / 2, ky = qy - kh / 2;
    if (kx < area.x) kx = area.x;
    if (kx + kw > area.x + area.w) kx = area.x + area.w - kw;
    if (ky < area.y) ky = area.y;
    if (ky + kh > area.y + area.h) ky = area.y + area.h - kh;
    const tui_rect k = tui_rect_make(kx, ky, kw, kh);
    s_pk_key = k;
    tui_fill(sf, k, ' ', TUI_ATTR(TUI_BLACK, TUI_GREEN));
    ls_rframe(sf, all, k, '=', TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_GREEN));
    tui_put_str(sf, all, kx + (kw - 6) / 2, ky + (kh - 1) / 2, "UNLOCK", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_GREEN));
    /* the fuse: what is left of the four seconds */
    if (kh >= 5) {
        const int fw = kw - 4;
        const int left = (int)((uint64_t)fw * (PK_ARM_MS - (now - s_pk_arm)) / PK_ARM_MS);
        for (int i = 0; i < fw; i++)
            tui_put_char(sf, all, kx + 2 + i, ky + kh - 2, i < left ? '-' : ' ', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_GREEN));
    }
}

const ls_tui_screen_t *ls_tui_screen_now(void) { return s_count ? s_screens[s_current] : NULL; }

#if LS_HAS_SLIDES
/* A key of the bottom sheet: the app's own deck key, answered by the app. */
bool ls_tui_router_deck(int row)
{
    const ls_tui_screen_t *s = s_screens[s_current];
    s_pk_last = pk_now();
    if (s_locked || s_pocket || !s || !s->touch) return false;
    const bool took = s->touch(0, row);
    if (took && s_tap_cb) s_tap_cb();
    return took;
}
/* The screen on its own, with the chrome round it and nothing over it: what a
   page beside this one looks like (ls_home_peek). */
void ls_tui_router_page(tui_surface *sf)
{
    const ls_tui_screen_t *s = s_count ? s_screens[s_current] : NULL;
    if (!sf || !s || !s->draw) return;
    const int th = tab_rows(), sr = status_rows();
    tui_frame_begin(sf);
    ls_btn_clear_hits();
    if (ls_wf_clear_hits) ls_wf_clear_hits();
    if (sr) draw_status(sf, sf->w);
    if (th) draw_tabs(sf, sf->w, 1, th);
    s->draw(sf, page_area(sf->w, sf->h));
}
bool ls_tui_router_over(void)
{
    return s_locked || s_pocket || s_help_open || ls_numpad_active() || ls_keyboard_active() || ls_picker_active();
}
#endif

/* A small move across a gap must not select either direct key. The key
   face carries the same frame bits on both boards. */
static bool crossed_frame(int col,int row)
{
    int a,b,x,y,cw,ch;
    if (!ls_tui_touch_tap_px(&a,&b,&x,&y)) return false;
    ls_tui_geometry(NULL,NULL,&cw,&ch);
    tui_surface *sf=ls_tui_surface();
    if (!sf || !cw || !ch || col<0 || row<0 || col>=sf->w || row>=sf->h) return false;
    int c=x/cw,r=y/ch;
    if (c<0 || c>=sf->w || r<0 || r>=sf->h) return true;
    int start=sf->back[row*sf->w+col].face, end=sf->back[r*sf->w+c].face;
    if (!(start&TUI_FACE)) return false;
    if (c!=col && (start&(c>col?TUI_RIGHT:TUI_LEFT))) return true;
    if (r!=row && (start&TUI_TEXT)==(r>row?TUI_BOTTOM:TUI_TOP)) return true;
    return !(end&TUI_FACE) && (c!=col || r!=row);
}

LS_COLD bool ls_tui_router_touch(int col, int row)
{
    if (crossed_frame(col,row)) return true;
    s_pk_last = pk_now();
    if (s_ex_eat_tap) { s_ex_eat_tap = false; return true; }
    if (s_pocket && !s_locked) { pocket_tap(col, row); return true; }
    if (s_touch_hook && !s_in_hook) {
        s_in_hook = true;
        const bool took = s_touch_hook(col, row);
        s_in_hook = false;
        return took;
    }
#if defined(ESP_PLATFORM) && LS_HAS_CARTOCORE
    extern bool ls_cartocore_dismiss(void);
    if (ls_cartocore_dismiss()) return true;
#endif
    const bool took = router_touch_dispatch(col, row);
    if (took && s_tap_cb) s_tap_cb();
    return took;
}

bool ls_tui_screen_direct_back(void)
{
    const ls_tui_screen_t *s=ls_tui_screen_now();
    if (!s || s_locked || s_pocket || s_touch_hook || !s_globals) return false;
#if LS_HAS_SLIDES
    if (ls_slide_opts().no_back) return false;
    if (s_current == 0) return ls_tui_router_over() || (ls_home_deep && ls_home_deep());
#endif
    return s_current != 0;
}

#if !defined(ESP_PLATFORM)
bool ls_tui_router_edge_back(int x0, int y0, int x1, int y1)
{
    if (!ls_tui_screen_direct_back()) return false;
    int cw = 10;
    ls_tui_geometry(NULL, NULL, &cw, NULL);
    const int dx = x1 - x0, dy = y1 - y0;
    if (x0 >= 2 * cw || dx < 4 * cw || dx * 2 <= abs(dy) * 3) return false;
    return ls_tui_router_key(LS_TK_ESC, 0);
}
#endif

LS_COLD bool ls_tui_router_drag(int x0, int y0, int x1, int y1)
{
    const ls_tui_screen_t *s = s_screens[s_current];
    if (!s || s_locked || s_pocket || s_touch_hook) return false;
    int cw = 10, ch = 17, cols, rows;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    drawn_size(&cols, &rows);
    const int dx = x1 - x0, dy = y1 - y0, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (!ls_tui_is_square() || y0 / ch < status_rows() || !s->swipe || s_help_open ||
        ls_numpad_active() || ls_keyboard_active() || ls_picker_active()) return false;
    /* four cells across or three down, and clearly one way */
    const bool across = ax >= 4 * cw && ax * 2 > ay * 3, down = ay >= 3 * ch && ay * 2 > ax * 3;
    if (!across && !down) return false;
    if (ls_slide_pick_lately()) return true;    /* the finger was choosing in a list */
    const bool took = s->swipe(across ? dx / cw : 0, down ? dy / ch : 0, x0 / cw, y0 / ch);
    if (took && s_tap_cb) s_tap_cb();
    return took;
}

LS_COLD static bool router_touch_dispatch(int col, int row)
{
    if (s_locked && s_lock_page && s_lock_page->touch) {
        (void)s_lock_page->touch(col, row);
        return true;
    }
#if LOCK_FALLBACK
    if (s_locked) {
        int cols, rows;
        drawn_size(&cols, &rows);
        if (col < 0 || col >= cols || row < 1 || row >= rows) return true;
        if (col < cols / 2) s_unlock_step = 1;
        else if (s_unlock_step) ls_tui_set_locked(false);
        return true;
    }
#endif


    /* The banner first, because it is drawn over everything. Only
       taps that land ON it are taken; everything else falls through to what
       it is covering. */
    if (ls_notify_touch(col, row)) return true;
    /* These stand under the title and the tabs, which stay on the glass and
       keep working: HOME is the way out of anything. */
    int cols, rows;
    drawn_size(&cols, &rows);
    const tui_rect page = page_area(cols, rows);
    if (row >= page.y || row < 0) {
        s_back_now = false;
        if (ls_numpad_active()) return ls_numpad_touch(col, row);
        if (ls_keyboard_active()) return ls_keyboard_touch(col, row);
        if (ls_picker_active() && ls_picker_touch(col, row)) return true;
    }

    if (s_help_open) {
        s_help_at = s_help_next;
        s_help_open = s_help_next > 0;
        return true;
    }
    const int th = tab_rows();
    if (ls_anim_active()) {
        ls_anim_cancel();
        /* The chrome was drawn during the opening. Body hit rectangles have
           not been drawn yet, so a body tap only dismisses decoration. */
        if (row >= page.y) return true;
    }

    if (row == 0 && status_rows()) {
        if (col <= s_home_x1) {
            if (ls_tui_screen_cell_back()) (void)ls_tui_router_key(LS_TK_ESC,0);
            else { entry_close(); ls_tui_screen_show(tab_screen(0)); }
        }
        return true;
    }
    if (row >= 1 && row < 1 + th) {
        for (int i = 0; i < tab_count(); i++)
            if (col >= s_tab_x0[i] && col <= s_tab_x1[i]) {
                entry_close();          /* also when it is this very app's tab */
                ls_tui_screen_show(tab_screen(i));
                return true;
            }
        return true;                    /* a miss on the strip is not a tap
                                           that should reach the screen */
    }

    if (row >= 0 && row < page.y) return true;   /* beside the lens */
    const int body_top = page.y, body_h = page.h;
    if (row < body_top || row >= body_top + body_h) return false;

    /* A screen that drew controls hit-tests its own rects. Only a
       screen that did not gets the fallback below, and the fallback is
       deliberately crude: it is for lists, and anything richer than a list
       should be answering for itself. */
    const ls_tui_screen_t *s = s_screens[s_current];
    if (s && s->touch && s->touch(col, row)) return true;

    if (s && s->key && body_h > 2) {
        int rel = row - body_top;
        ls_tk_t k = rel < body_h / 3        ? LS_TK_UP
                  : rel > body_h * 2 / 3    ? LS_TK_DOWN
                                            : LS_TK_ENTER;
        if (s->key(k, 0)) return true;
    }
    return false;
}

static bool (*s_over_key)(ls_tk_t key);
void ls_tui_over_key_set(bool (*fn)(ls_tk_t key)) { s_over_key = fn; }

LS_COLD bool ls_tui_router_key(ls_tk_t key, char ch)
{
    s_pk_last = pk_now();
    if (s_over_key && !s_locked && s_over_key(key)) return true;
    /* Ctrl+L: one chord on a USB or BLE keyboard (ch 12); on the T-Display's
       own keyboard CTRL is a key of its own, so CTRL then L within 1.5 s. */
    static uint32_t ctrl_ms;
    if (key == LS_TK_CTRL) ctrl_ms = s_pk_last ? s_pk_last : 1;
    const bool ctrl_l = ch == 12 || ((ch == 'l' || ch == 'L') && ctrl_ms && s_pk_last - ctrl_ms < 1500);
    if (key != LS_TK_CTRL && ch) ctrl_ms = 0;
    if (ctrl_l && !s_locked) { ls_tui_pocket_set(!s_pocket); return true; }
    if (s_key_hook && !s_in_hook) {
        s_in_hook = true;
        const bool took = s_key_hook(key, ch);
        s_in_hook = false;
        return took;
    }
    if ((key == LS_TK_WHEEL_UP || key == LS_TK_WHEEL_DOWN) && !(s_screens[s_current] && s_screens[s_current]->wheel))
        key = key == LS_TK_WHEEL_UP ? LS_TK_UP : LS_TK_DOWN;
#if defined(ESP_PLATFORM) && LS_HAS_CARTOCORE
    extern bool ls_cartocore_dismiss(void);
    if (key != LS_TK_NONE && ls_cartocore_dismiss()) return true;
#endif
    if (s_locked && s_lock_page && s_lock_page->key) {
        (void)s_lock_page->key(key, ch);
        return true;
    }
#if LOCK_FALLBACK
    if (s_locked) {
        if (key == LS_TK_LEFT) s_unlock_step = 1;
        else if (key == LS_TK_RIGHT && s_unlock_step) ls_tui_set_locked(false);
        else s_unlock_step = 0;
        return true;
    }
#endif

    /* Help swallows everything while it is up, so there is always a way out
       of it and it can never trap a key the screen underneath wanted. */
    /* A passive notice can clear as Back continues to the current screen. */
    if (key == LS_TK_ESC) (void)ls_notify_key(key);
    else if (ls_notify_key(key)) return true;

    if (s_help_open) {
        if (key == LS_TK_ESC || key == LS_TK_F10 || key == LS_TK_ENTER)
            s_help_open = false;
        return true;
    }
    if (!s_globals && ls_anim_active()) ls_anim_cancel();
    if (ls_anim_active()) {
        ls_anim_cancel();
        /* Navigation and OPTIONS do not depend on body hit rectangles. Keep
           ordinary control keys as dismiss-only until the screen is drawn. */
        if (!((key >= LS_TK_F1 && key <= LS_TK_F11) ||
              key == LS_TK_TAB || key == LS_TK_ESC ||
              (key == LS_TK_CHAR && ch == 'o'))) return true;
    }

    /* The screen gets first refusal. Only what it does not want reaches the
       global bindings, so a screen with a text field can keep TAB. */
    const ls_tui_screen_t *s = s_screens[s_current];
    /* The keypad takes everything while it is up. Before the
       screen, because the screen's own shortcuts are letters and a keypad
       that let 'f' through would open a second one on top of itself. */
    if (key == LS_TK_ESC && close_cell_menu()) return true;
    if (ls_numpad_active()) return ls_numpad_key(key, ch);
    /* Before the screen, because every letter is text while it is
       up and a screen that still saw them would be running its own
       shortcuts while somebody wrote a message. */
    if (ls_keyboard_active()) return ls_keyboard_key(key, ch);
    /* Before the screen, because the list filters on letters and a
       screen that still saw them would be running its own shortcuts while
       somebody typed a place name. */
    if (ls_picker_active() && ls_picker_key(key, ch)) return true;

    if (key != LS_TK_ESC) s_back_now = false;
    else if (s_globals && s_back_now && s_back_from == s_current) { ls_tui_screen_show(s_back_to); return true; }
    if (s && s->key && s->key(key, ch)) return true;
    /* In a desk window the desk owns these: nothing jumps HOME or switches
       tabs behind the window's back. */
    if (!s_globals) return false;

    switch (key) {
    case LS_TK_F1: case LS_TK_F2: case LS_TK_F3: case LS_TK_F4:
    case LS_TK_F5: case LS_TK_F6: case LS_TK_F7: case LS_TK_F8: {
        /* The function keys ARE the numbers printed on the strip. */

        const int slot = key - LS_TK_F1;
        /* F8 past the last tab is the keyboard light, one key from
           anywhere instead of a trip to SET > POWER. */
        if (key == LS_TK_F8 && slot >= tab_count() && s_keylight_cb) {
            s_keylight_cb();
            return true;
        }
        if (slot < tab_count()) ls_tui_screen_show(tab_screen(slot));
        return true;
    }
    case LS_TK_F9:
        /* The same step the Theme row takes, and like that row it
           leaves Daylight alone: under Daylight it moves the theme Daylight
           will hand back to. F9 is a keyboard key, so it is pressed in
           landscape, and the landscape status row names that theme beside
           the word Daylight - the press is not silent. */
        ls_tui_set_theme(ls_tui_theme_next(ls_tui_get_theme()));
        return true;
    case LS_TK_F11:
        if (s_rotate_cb) s_rotate_cb();
        return true;
    case LS_TK_F10:
        s_help_at = 0;
        s_help_open = true;
        return true;
    case LS_TK_TAB:
        ls_tui_screen_next();
        return true;
    case LS_TK_ESC:
        /* ESC that nothing else wanted goes to the directory. Screen 0
           is the directory by registration order, and having one key that
           always lands somewhere known is what makes an unfamiliar screen
           safe to poke at. */
        ls_tui_screen_show(s_back_from == s_current ? s_back_to : 0);
        return true;
    default:
        return false;
    }
}

/* Past the hooks: what the desk calls to hand a window's app its input. */
bool ls_tui_router_key_direct(ls_tk_t key, char ch)
{
    const bool was = s_in_hook;
    s_in_hook = true;
    const bool took = ls_tui_router_key(key, ch);
    s_in_hook = was;
    return took;
}

bool ls_tui_router_touch_direct(int col, int row)
{
    const bool was = s_in_hook;
    s_in_hook = true;
    const bool took = ls_tui_router_touch(col, row);
    s_in_hook = was;
    return took;
}
