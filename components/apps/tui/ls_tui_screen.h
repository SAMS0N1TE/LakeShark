/* Screen registry and router for the TUI. */

#ifndef LS_TUI_SCREEN_H
#define LS_TUI_SCREEN_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "ls_tui.h"

/* Shared by the app directory and router so every registered app fits. */
#define LS_TUI_MAX_SCREENS 64

/* Keys as the screens see them. Characters arrive as themselves; everything
   else is one of these. Deliberately the same vocabulary as tui_key_t in
   app_registry.h, which was designed for this and never wired up. */
typedef enum {
    LS_TK_NONE = 0,
    LS_TK_CHAR,          /* the character is in the `ch` argument */
    LS_TK_UP, LS_TK_DOWN, LS_TK_LEFT, LS_TK_RIGHT,
    LS_TK_ENTER, LS_TK_ESC, LS_TK_TAB, LS_TK_BACKSPACE,
    LS_TK_F1, LS_TK_F2, LS_TK_F3, LS_TK_F4, LS_TK_F5,
    LS_TK_F6, LS_TK_F7, LS_TK_F8, LS_TK_F9, LS_TK_F10, LS_TK_F11,
    /* Keys the T-Deck has and nothing was listening to. */

    LS_TK_ALT, LS_TK_CTRL, LS_TK_FN, LS_TK_META, LS_TK_MIC,

    LS_TK_MIC_HOLD,
    /* The mouse wheel, from a remote screen. Only a screen with .wheel set gets
       these; every other screen gets UP and DOWN, as it always did. */
    LS_TK_WHEEL_UP, LS_TK_WHEEL_DOWN,
    /* Desktop extensions: append only; the input wire protocol uses these IDs. */
    LS_TK_F12, LS_TK_HOME, LS_TK_END, LS_TK_PGUP, LS_TK_PGDN,
    LS_TK_INSERT, LS_TK_DELETE, LS_TK_MENU, LS_TK_SHIFT,
    /* Bluetooth keyboards: locks and media keys. */
    LS_TK_CAPS_LOCK, LS_TK_NUM_LOCK, LS_TK_MEDIA_PLAY, LS_TK_MEDIA_STOP,
    LS_TK_MEDIA_NEXT, LS_TK_MEDIA_PREV, LS_TK_VOLUME_UP,
    LS_TK_VOLUME_DOWN, LS_TK_MUTE,
    /* Untranslated keyboard usages retain a distinct key code for raw desktop
       consumers. Character generation remains in the layout adapter. */
    LS_TK_HID_USAGE_BASE = 0x100,
} ls_tk_t;

typedef struct ls_tui_screen_s {
    const char *name;                 /* short: shown in the tab strip */
    const char *hint;                 /* key hints for the bottom bar */
    void (*enter)(void);              /* optional */
    void (*leave)(void);              /* optional */
    void (*draw)(tui_surface *sf, tui_rect area);
    /* Return true when the key was consumed. Anything not consumed falls
       through to the router, which owns screen switching and global keys, so
       a screen never has to know about its neighbours. */
    bool (*key)(ls_tk_t key, char ch);
    /* A tap, in cells, already resolved to the screen's own area.
       Optional: a screen that leaves this NULL still gets the router's
       fallback, which turns a tap into UP, DOWN or ENTER by where it landed.
       That fallback is enough to drive a list and hopeless for anything with
       controls in it, which is why every screen with buttons implements this
       and hit-tests the same rects it drew. */
    bool (*touch)(int col, int row);

    /* A square face: a finger that crossed the app and lifted, in cells, dx
       right and dy down, with the cell it began on. Only the longer way is
       given, the other is 0. Not called for the edge sheets, nor for a tap.
       Sideways is the app's own next (left) and previous (right). */
    bool (*swipe)(int dx, int dy, int col, int row);

    /* Which receiver this screen needs running, by the name the firmware's mode table uses: "P25", "ADS-B", "FM", "REC". */

    const char *radio;
    bool hold_auto_rotation; /* Sensor instruments keep their entry orientation. */
    /* Opt in only when pixels are owned by the cell/image renderer (or a
       reservation is released on leave). Two such screens can diff across
       a switch; direct framebuffer writers retain the full repaint. */
    bool diff_switch;
    bool hint_in_help;       /* the hint is for HELP alone, not the footer */
    bool wheel;              /* takes LS_TK_WHEEL_* rather than UP/DOWN for the mouse wheel */
} ls_tui_screen_t;

/* Another word than its name in the bar for the open screen, from its own
   draw; NULL, or another screen, brings the name back. A literal. */
void ls_tui_screen_title(const char *word);

/* Registration is by pointer and the descriptor must outlive the program -
   these are static tables, not allocations. Returns the index, or -1 if full. */
int  ls_tui_screen_register(const ls_tui_screen_t *screen);
int  ls_tui_screen_count(void);
int  ls_tui_screen_current(void);
bool ls_tui_screen_holds_rotation(void);
/* The current screen asks to keep its orientation for now, on top of its
   hold_auto_rotation; any screen switch lets go, as with set_bare. */
void ls_tui_screen_hold_rotation(bool on);
/* Short name of a registered screen, or NULL when the index is out of
   range. Exists so the console can say which screen an injected key
   reached - driving this board blind over serial is the normal case. */
const char *ls_tui_screen_name(int index);
/* Last eight requests, oldest first. Completion is the first presented frame
   containing the destination body after its opening animation. Superseded
   requests remain visible with complete=false. All times are monotonic. */
typedef struct {
    int from, to;
    uint32_t first_us, last_us, frames, worst_us, worst_cells;
    uint32_t writeback_us, worst_writeback_us;
    /* Same worst frame: app composition and raster/diff (excluding sync). */
    uint32_t worst_draw_us, worst_raster_us;
    bool complete;
} ls_tui_transition_t;
int ls_tui_transitions(ls_tui_transition_t out[8]);
void ls_tui_transition_present(uint32_t present_us, int cells, uint32_t sync_us);
/* Last transition into this screen. Zero means the corresponding present
   has yet to reach the framebuffer. The body excludes the opening splash. */
void ls_tui_transition_first(int screen, uint32_t *first_us, uint32_t *body_us);

/* Slide controls (ls_slide.h): press a key of the app's deck by its row; the
   screen showing; and whether something covers it or has it locked. */
bool ls_tui_router_deck(int row);
const ls_tui_screen_t *ls_tui_screen_now(void);
bool ls_tui_router_over(void);
/* The current screen and its chrome, no overlay, into any surface. */
void ls_tui_router_page(tui_surface *sf);

void ls_tui_screen_show(int index);
/* The row of tabs off the glass; whoever asks has them somewhere else. */
void ls_tui_screen_hide_tabs(bool hide);
/* Told which screen is about to open, before the open one leaves and the new
   one asks for its memory. */
void ls_tui_screen_on_move(void (*fn)(const ls_tui_screen_t *to));
/* The same, made at the start of the next frame's draw: for a switch asked
   from inside the screen that would leave (an SD app's callback, through
   lap_action), so that screen is not closed while its own code runs. */
void ls_tui_screen_show_later(int index);
/* BACK out of `from` goes to `to` instead of HOME, once, for as long as `from`
   stays in front: a frequency opened from a waterfall comes back to it. With
   nothing pressed there first, one BACK does it from any page of that app. */
void ls_tui_screen_back_to(int from, int to);
/* In enter(): this is that return, so be as you were. */
bool ls_tui_screen_came_back(void);
/* The switch show_later left, taken once: -1 when there is none, and dropped
   (-1) while the lock is up, so it never lands under the lock page. The
   router takes it at the start of its draw; the desk at the start of its own,
   where it opens that app's window. */
int ls_tui_screen_take_later(void);
/* Drop the tab strip while the current screen wants its room; any screen
   switch brings it back. */
void ls_tui_screen_set_bare(bool on);
/* Bare and no status or hint row either: every cell to the screen. */
void ls_tui_screen_set_full(bool on);
bool ls_tui_screen_is_full(void);
/* After set_full: a full screen that is only looked at, so the slide sheets
   keep the reach they have in any app. Without it a full screen is a game and
   keeps all but a thin edge. Goes when full does. */
void ls_tui_screen_keep_edges(void);
bool ls_tui_screen_owns_edges(void);
bool ls_tui_screen_is_bare(void);

/* "Run this receiver", or NULL for "nothing here needs one". */

void ls_tui_radio_want(const char *mode_name);
/* Whether the screen now shown is a radio app: background leases on the
   LoRa chip are dropped while it is not. */
void ls_tui_radio_screen(bool radio_app);

/* The mode currently claimed, or NULL when nothing is. The same
   strings a screen puts in its `radio` field, so a directory lamp and a
   screen's claim cannot disagree about which app owns the receiver. Stubbed
   on the host bench alongside ls_tui_radio_want. */
const char *ls_tui_radio_claimed(void);
/* A dispatcher returns true when it queued the switch for the UI task. */
void ls_tui_screen_set_dispatch_cb(bool (*cb)(int index));
void ls_tui_screen_next(void);
void ls_tui_screen_prev(void);

/* Draw one frame: chrome, then the active screen into what is left. Does not
   present; the caller decides when, because it owns the frame cadence. */
void ls_tui_set_locked(bool locked);
bool ls_tui_locked(void);
/* The page drawn while locked, below the status row (ls_lock.c installs
   one). Without it the router draws its own two-tap page. Its touch and key
   take everything while locked. */
typedef struct {
    void (*draw)(tui_surface *sf, tui_rect area);
    bool (*touch)(int col, int row);
    bool (*key)(ls_tk_t k, char ch);
} ls_tui_lock_page_t;
void ls_tui_set_lock_page(const ls_tui_lock_page_t *page);

/* Lays out from the surface it is handed (sf->w x sf->h), not the grid, so
   the desk can run it in a window's own surface; taps then arrive in that
   surface's cells. ls_tui_is_wide answers for the surface drawn last. */
void ls_tui_router_draw(tui_surface *sf);

/* Desk mode: false switches off the router's global keys (F1-F11, TAB, ESC
   to HOME); a key the screen does not take is then returned unconsumed. */
void ls_tui_router_set_globals(bool on);
bool ls_tui_router_globals(void);
/* Hooks in front of ls_tui_router_key and ls_tui_router_touch: when set,
   the public entry points call them instead, and a call made from inside a
   hook goes to the router itself. NULL removes them. */
void ls_tui_router_set_hooks(bool (*key)(ls_tk_t key, char ch), bool (*touch)(int col, int row));
bool ls_tui_router_key_direct(ls_tk_t key, char ch);
bool ls_tui_router_touch_direct(int col, int row);
/* The current screen's left status text, and the clock as last set. */
const char *ls_tui_status_left(void);
const char *ls_tui_status_clock(void);

/* Feed a key. The active screen sees it first; the router handles what is
   left over. Returns true when anything consumed it. */
bool ls_tui_router_key(ls_tk_t key, char ch);
/* Something lying over the app that keys go to first: true took it. */
void ls_tui_over_key_set(bool (*fn)(ls_tk_t key));

bool ls_tui_router_touch(int col, int row);
/* A finished drag, start and end in grid pixels (ls_tui_touch_drags). */
bool ls_tui_router_drag(int x0, int y0, int x1, int y1);
bool ls_tui_screen_cell_back(void);
bool ls_tui_screen_direct_back(void);
#if !defined(ESP_PLATFORM)
bool ls_tui_router_edge_back(int x0, int y0, int x1, int y1);
#endif

/* Pocket lock, inside any app: the app keeps running and drawing, but
   touch (taps, drags, a store app's own touch) does nothing. A tap shows an
   UNLOCK key somewhere else on the screen for four seconds; tapping that
   key unlocks. Keys still work. Lock by holding the status row for a
   second, by Ctrl+L, from an app's OPTIONS, or by an app's auto lock. */
bool ls_tui_pocket_locked(void);
void ls_tui_pocket_set(bool on);
void ls_tui_pocket_say(void);           /* the screen just lit: say again how to unlock */
/* Lock after this long with no touch or key (0 off). An app sets it while
   it is on screen and clears it when it leaves. */
void ls_tui_pocket_auto(uint32_t ms);

/* How many of the registered screens are on the tab strip. */

void ls_tui_screen_set_tab_count(int n);

/* Name the strip's destinations outright. */

void ls_tui_screen_set_tabs(const int *indices, int n);
/* The screen a place on the strip opens, -1 past its end. */
int ls_tui_screen_tab(int slot);

/* Where a registered screen sits in the register, or -1. The tab list is
   written in screen indices and everything else names apps; this is how a
   caller crosses between them without counting. */
int ls_tui_screen_index_of(const ls_tui_screen_t *screen);

/* Split a rect into two, along whichever axis has room. */

void ls_tui_split(tui_rect area, tui_rect *first, tui_rect *second);

void ls_tui_split_at(tui_rect area, int want, tui_rect *first,
                     tui_rect *second);

/* True when the grid is wider than it is tall. A screen should rarely need
   this; if it does, prefer ls_tui_split. */
bool ls_tui_is_wide(void);

/* True while a physical keyboard is attached. This, not the orientation,
   decides whether controls carry key legends: landscape does not mean a
   keyboard, and a keyboard does not mean landscape. */
bool ls_tui_keyboard_mode(void);

/* Turning the screen is the router's to ask for and somebody else's to do:
   the rotation lives in the display layer, which this component deliberately
   knows nothing about. F11 lands here; took the status-row tap out. */
void ls_tui_screen_set_rotate_cb(void (*cb)(void));

/* F8, where it is not a tab: the keyboard light, the same step as
   SET > POWER > Keyboard light. The board's UI sets it; unset, F8 stays a
   tab key and nothing else. */
void ls_tui_screen_set_keylight_cb(void (*cb)(void));

/*"Stop the session and start it again."

   The grid is settled at ls_tui_begin and nothing may change it while a
   session is running, so a setting that changes the grid - the font - cannot
   apply itself. It asks, the same way the rotate control does, and the owner
   of the session does the stop and the start. NULL, and the setting is not
   offered. */
/* Rotations so far, and what the last rebuild cost in milliseconds.
   Whoever owns the session calls ls_tui_rebuild_note when one finishes; a
   build with no such session never calls and the count stays zero. */
void     ls_tui_rebuild_note(uint32_t ms);
uint32_t ls_tui_rebuild_count(void);
uint32_t ls_tui_rebuild_ms(void);

/* Called once whenever a tap was CONSUMED by something. Installed by
   whoever assembles the interface; a build with no way to answer a tap
   installs nothing and the router behaves exactly as before. */
void ls_tui_set_tap_cb(void (*cb)(void));

void ls_tui_screen_set_regrid_cb(void (*cb)(void));
void ls_tui_screen_request_regrid(void);
bool ls_tui_screen_can_regrid(void);

/* Status line content the router paints along the top. Set from wherever the
   truth lives; the router does not go looking for it. */
void ls_tui_status_set(const char *left, const char *right);

/* The clock the status row shows where the turn control was. The
   router draws the text it is given and knows nothing about time: the caller
   decides what the time is and whether it is known. At most LS_TUI_CLOCK_W
   characters; an empty string draws nothing. */
void ls_tui_status_set_clock(const char *text);

#ifdef __cplusplus
}
#endif

#endif /* LS_TUI_SCREEN_H */
