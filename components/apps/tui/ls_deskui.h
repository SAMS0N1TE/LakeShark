/* Desk widgets: what an app laid out for a desk window is made of.

   On the desk an app has a mouse and a real keyboard, so it can have what a
   desktop program has: a menu bar with drop-downs, a menu under the right
   button, a table with a header to click and a scroll strip, a text field
   with a caret. These are those, drawn in cells in the house style (lines,
   black ground, a hue), each recording where it drew so a click is tested
   against the same rects. None of them owns any state but what the caller
   hands it, and none allocates.

   Only a build that has the desk compiles them (LS_TUI_HAS_COMPACT, see
   ls_tui_ui.h); a touch build carries none of it. First used by FREQS
   (screens/ext/scr_freqs_desk.c). */
#ifndef LS_DESKUI_H
#define LS_DESKUI_H

#include <stdbool.h>
#include <stdint.h>

#include "ls_tui_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ================================================================ THE KIT ==

   Sections for a window's body, the way a Delphi or WinForms 1.x form is
   made: etched group boxes on the face, sunken wells on the contrast ground
   for lists, text and fields, sunken black glass for scopes and maps, VFD
   readouts for frequencies and big numbers, one status bar of sunken panes.

   In a desk window each one names its rect to the desk (ls_ink_well,
   ls_ink_bevel, ls_ink_keep), which gives it the scheme's grounds and real
   light and dark bevel lines in every scheme: white wells and white/grey
   lines on Classic's silver, black wells on a dark face. Without a desk (a
   touch build, or the handheld view of the same board) they draw plain
   boxes in the house style and keep nothing: no RAM, no state. Every one
   clips to `r`, and none allocates. They are built in ls_tui_ui.c, beside
   the shared widgets that use them, so every build that draws has them. */

/* An etched group box with its caption on the top line; answers the inside
   (r less its frame). The inside is not cleared: it is the face. */
tui_rect ls_dui_group(tui_surface *sf, tui_rect r, const char *caption);
/* The same with the caption in `cap` (app colours), drawn etched even
   without a desk: ls_panel_box's desk form. */
tui_rect ls_dui_group_ink(tui_surface *sf, tui_rect r, const char *caption, uint8_t cap);
/* A sunken well: thin dark line top and left, light line bottom and right,
   hugging an inside on the contrast ground (white on silver). For lists,
   text and fields. `caption` (may be NULL) sits on its top edge like a
   label. Answers the inside, cleared. */
tui_rect ls_dui_well(tui_surface *sf, tui_rect r, const char *caption);
/* Sunken black glass for a scope, waterfall or map: the well's frame, the
   inside kept black in every scheme (ls_ink_keep). Answers the inside, cleared. */
tui_rect ls_dui_glass(tui_surface *sf, tui_rect r);

/* A VFD readout on its own black glass, filling `r`: big seven-segment
   figures when r.h >= 3 and they fit (5 rows tall from r.h >= 5), else one
   row of lit text. Unlit segments of every figure show faintly behind the
   lit ones (ghost 8s, in the dimmest shade of the hue). Figures, '-', '.',
   ':' and blanks are segments; any other letter ("MHz") is lit text on the
   bottom row. Nothing moves unless `text` does. */
enum {
    LS_DUI_VFD_CYAN = 0, LS_DUI_VFD_GREEN = 1, LS_DUI_VFD_AMBER = 2,  /* the lit hue */
    LS_DUI_VFD_LEFT = 4,       /* from the left edge instead of centred */
    LS_DUI_VFD_SMALL = 8,      /* one row even when r is tall */
    LS_DUI_VFD_BARE = 16,      /* no ghost 8s: only what is lit */
};
void ls_dui_vfd(tui_surface *sf, tui_rect r, const char *text, int flags);
/* The two inks of a VFD hue: lit and ghost (app colour space). */
void ls_dui_vfd_inks(int flags, uint8_t *lit, uint8_t *ghost);
/* One seven-segment figure `c` in a w x h box (w >= 3, h 3 or 5) at x, y:
   lit strokes in `lit`, the rest of an 8 in `ghost` (0: none). Answers false
   for a character that has no segments. The caller grounds it. */
bool ls_dui_seg(tui_surface *sf, tui_rect clip, int x, int y, int w, int h, char c, uint8_t lit, uint8_t ghost);
/* Whether `c` is drawn as segments (figures, '-', blank). */
bool ls_dui_seg_has(char c);

/* One status bar on `row`: n sunken panes, pane i `w[i]` cells wide (0: it
   takes what is left), its text cut to fit. NULL panes are left blank. */
void ls_dui_status(tui_surface *sf, tui_rect row, const char *const *panes, const int *w, int n);

/* A Win98 tab control filling `r`: the n tabs on its first two rows (the
   chosen one, `sel`, a row taller and open into its page), the page a raised
   frame from the third row down. tx/tw (may be NULL, n long) get where each
   tab was drawn (x -1 when it did not fit); a tab takes clicks on r's first
   two rows. Answers the page's inside, not cleared (it is the face). */
tui_rect ls_dui_tabs(tui_surface *sf, tui_rect r, const char *const *names, int n, int sel,
                     int16_t *tx, int16_t *tw);

/* The frame the well and the glass have, alone: thin lines hugging the
   inside of r, sunken (dark top/left) or raised (light top/left). */
void ls_dui_edge(tui_surface *sf, tui_rect r, bool sunken);
/* A one-row sunken field `w` cells wide at x, y: a thin dark line at its
   left, a light one at its right, the w - 2 cells between on the contrast
   ground and cleared. Answers those cells. Without a desk: "[        ]". */
tui_rect ls_dui_field(tui_surface *sf, tui_rect clip, int x, int y, int w);
/* The one-row cap of a raised (or, `down`, pressed) key over x..x+w-1:
   light line left, dark right. The caller has drawn the cap's face and
   words between; this puts the two ends on and names them. */
void ls_dui_cap_ends(tui_surface *sf, tui_rect clip, int x, int y, int w, bool down);
/* The desk is drawing this frame in a window with its colour roles on:
   the kit's sections are the desk's. */
bool ls_dui_desk(void);

#ifdef __cplusplus
}
#endif

#if LS_TUI_HAS_COMPACT

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------ the right button -- */

/* The screen that is drawing claims the right button for this frame's
   layout: `fn` gets the cell (in the screen's own area) and answers true
   when it opened a menu of its own. A screen that does not claim, or
   answers false, gets the desk's window menu as before. The claim holds
   for the screen that made it and no other. */
void ls_dui_context_claim(bool (*fn)(int col, int row));
/* The desk asks; false when the current screen has no claim or declined. */
bool ls_dui_context_fire(int col, int row);

/* ------------------------------------------------------------ the pointer -- */

/* Where the mouse rests in the window being drawn, in its own cells; the
   desk says before each frame. False when it is not over the window. */
void ls_dui_pointer_set(int col, int row);
bool ls_dui_pointer(int *col, int *row);
bool ls_dui_over(tui_rect r);

/* ---------------------------------------------------- the desk's own menus -- */

/* A window whose app draws a menu bar (ls_dui_bar_draw) has no second bar
   from the desk above it. The desk's menus hang from the app's bar instead:
   " Desk  Window  Help " after the app's titles. The desk reads where they
   were drawn after the frame and opens them itself; a click there never
   reaches the app. */
#define LS_DUI_SHELL_TITLES 3
typedef struct {
    bool drawn;                             /* the app drew a bar this frame */
    int16_t y, x[LS_DUI_SHELL_TITLES + 1];  /* the row; where each title starts, x[0] < 0 when none fitted */
} ls_dui_shellbar_t;
/* The desk, before a frame: forget the last bar; `open` is the desk menu
   that is down (0..2), -1 none. */
void ls_dui_shellbar_begin(int open);
const ls_dui_shellbar_t *ls_dui_shellbar(void);

/* ------------------------------------------------------------ text field -- */

#define LS_DUI_TEXT 160
typedef struct {
    char text[LS_DUI_TEXT];
    uint8_t len, caret, max;        /* max: characters it may hold */
} ls_dui_edit_t;

void ls_dui_edit_set(ls_dui_edit_t *e, const char *text, int max);
/* Characters, Backspace, Delete, Left, Right, Home, End. True when the key
   was the field's; Enter, Esc, Tab and the rest are the caller's. */
bool ls_dui_edit_key(ls_dui_edit_t *e, ls_tk_t k, char ch);
/* "[text_   ]" in `w` cells; the text scrolls to keep the caret in view.
   `x_hit` (may be NULL) gets the column of the first text cell and the
   index of the character there, for ls_dui_edit_click. */
void ls_dui_edit_draw(tui_surface *sf, tui_rect clip, int x, int y, int w,
                      const ls_dui_edit_t *e, bool focus, uint8_t ink);
/* A click at column `col` of a field drawn at x with width w. */
void ls_dui_edit_click(ls_dui_edit_t *e, int x, int w, int col);

/* ------------------------------------------------------------- clipboard -- */

/* One line of text the desk's programs pass between them: an id copied in
   MESH is there to paste into a field of NOTES. It is the board's own, not
   the PC's; it lasts until the next copy or a restart. */
void ls_dui_clip_set(const char *text);
const char *ls_dui_clip_get(void);          /* "" when nothing was copied */
/* The clipboard typed in at the caret, as much as the field holds. True
   when anything went in. */
bool ls_dui_edit_paste(ls_dui_edit_t *e);

/* ------------------------------------------------------------- one frame -- */

/* A box with its title and, at the right of the top edge, a quieter note
   ("3 of 12"). `lit`: the pane the keyboard is in. Answers the inside. */
static inline tui_rect ls_dui_pane(tui_surface *sf, tui_rect r, const char *title, const char *note, uint8_t hue, bool lit)
{
    if (r.w < 2 || r.h < 2) return tui_rect_make(r.x, r.y, 0, 0);
    ls_panel_box(sf, r, title, lit ? (uint8_t)(hue | TUI_BRIGHT) : hue);
    int t = 0;
    while (title && title[t]) t++;
    /* The pane the keyboard is in wears the scheme's title colours on its caption. */
    if (lit && t && r.w > t + 6) {
        const uint8_t cap = ls_ink(LS_INK_TITLE, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
        tui_put_char(sf, r, r.x + 1, r.y, ' ', cap);
        tui_put_str(sf, r, r.x + 2, r.y, title, cap);
        tui_put_char(sf, r, r.x + 2 + t, r.y, ' ', cap);
    }
    if (note && *note) {
        int w = 0;
        while (note[w]) w++;
        const int x = r.x + r.w - w - 2;
        if (x > r.x + t + 4) tui_put_str(sf, r, x, r.y, note, TUI_ATTR(hue, TUI_BLACK));
    }
    return tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
}

/* ----------------------------------------------------------------- menus -- */

enum { LS_DUI_OFF = 1, LS_DUI_CHECK = 2, LS_DUI_SEP = 4, LS_DUI_HEAD = 8 };
typedef struct {
    const char *label;      /* NULL with LS_DUI_SEP */
    const char *keys;       /* the shortcut, shown at the right; NULL for none */
    int16_t id;             /* what a choice answers, >= 0 */
    uint8_t flags;          /* LS_DUI_OFF greyed, LS_DUI_CHECK ticked, LS_DUI_SEP a rule,
                               LS_DUI_HEAD a caption that cannot be chosen */
    uint8_t hue;            /* 0: the menu's own */
} ls_dui_item_t;

typedef struct {
    const ls_dui_item_t *items;
    int n, sel, first;
    int x, y;               /* where it was asked to open */
    int bar;                /* the menu bar title it hangs from, -1 for none */
    bool open;
    uint8_t hue;
    tui_rect box;           /* where the last draw put it */
} ls_dui_popup_t;

/* What a key or a click did to an open popup. A choice is its id (>= 0). */
enum { LS_DUI_NONE = -1, LS_DUI_CLOSED = -2, LS_DUI_PREV = -3, LS_DUI_NEXT = -4 };

void ls_dui_popup_open(ls_dui_popup_t *p, const ls_dui_item_t *items, int n, int x, int y, int bar, uint8_t hue);
/* Drawn inside `area`, moved and cut to fit; a list too long scrolls. */
void ls_dui_popup_draw(tui_surface *sf, tui_rect area, ls_dui_popup_t *p);
/* Up, Down, Home, End, Enter, Esc, a letter (the next item that starts with
   it); Left and Right answer LS_DUI_PREV / LS_DUI_NEXT for a menu bar. */
int  ls_dui_popup_key(ls_dui_popup_t *p, ls_tk_t k, char ch);
/* A click: a choice, LS_DUI_NONE on a rule or a greyed row, LS_DUI_CLOSED
   outside the box. */
int  ls_dui_popup_tap(ls_dui_popup_t *p, int col, int row);

/* A menu bar on one row: " File  Edit  View ". `open` is the title whose
   menu is down (-1 none). Fills x[0..n] with where each title starts (x[n]
   is the end), for ls_dui_bar_hit and for hanging a popup. */
void ls_dui_bar_draw(tui_surface *sf, tui_rect row, const char *const *titles, int n, int open,
                     uint8_t hue, int16_t *x);
int  ls_dui_bar_hit(const int16_t *x, int n, int col);

/* ----------------------------------------------------------------- table -- */

#define LS_DUI_COLS 12
enum { LS_DUI_RIGHT = 1, LS_DUI_FLEX = 2 };
typedef struct {
    const char *title;
    uint8_t w, min;         /* the width it wants; the least a flexing one takes */
    uint8_t flags;          /* LS_DUI_RIGHT: numbers; LS_DUI_FLEX: takes the slack */
    uint8_t drop;           /* 0 never dropped; else the higher goes first when narrow */
} ls_dui_col_t;

typedef struct {
    tui_rect head, body, strip;         /* the header row, the rows, the scroll strip */
    int16_t x[LS_DUI_COLS];             /* per column id: where it starts, -1 when not shown */
    uint8_t w[LS_DUI_COLS];
    int first, rows;                    /* the window on the list */
    int16_t band_row;                   /* the body row ls_dui_table_row put a band on, -1 none */
    uint8_t band_attr;
} ls_dui_table_t;

/* Lay `n` columns out in `r` (one header row, then the rows, a two-cell
   scroll strip at the right). `shown` is a bit per column id the user wants;
   the ones that do not fit are dropped by their `drop` order. */
void ls_dui_table_layout(ls_dui_table_t *t, tui_rect r, const ls_dui_col_t *cols, int n, uint32_t shown);
/* The header: titles, the sorted one bright with its arrow. */
void ls_dui_table_head(tui_surface *sf, const ls_dui_table_t *t, const ls_dui_col_t *cols, int n,
                       int sort_col, bool desc, uint8_t hue);
/* One cell's text in its column on body row `r`, cut to the column. */
void ls_dui_table_cell(tui_surface *sf, const ls_dui_table_t *t, const ls_dui_col_t *cols, int col,
                       int r, const char *text, uint8_t attr);
/* Begin body row `r`: the selection bar when `on` (the scheme's Selected
   Items colour; its quieter one when the keyboard is elsewhere, `focus`
   false), a quiet band when the pointer rests on the row, nothing
   otherwise. The cells of that row then take the band's colours. Answers
   true when the pointer is on the row. */
bool ls_dui_table_row(tui_surface *sf, ls_dui_table_t *t, int r, bool on, bool focus);
/* The colours for a line the pointer or the selection is on, outside a
   table: 0 when neither (draw as usual), else the band to fill and write in. */
uint8_t ls_dui_line(tui_surface *sf, tui_rect line, bool on, bool focus);
/* Keep `sel` inside the window, and the window inside the list. */
void ls_dui_table_follow(ls_dui_table_t *t, int sel, int total);
void ls_dui_table_clamp(ls_dui_table_t *t, int total);
void ls_dui_table_strip(tui_surface *sf, const ls_dui_table_t *t, int total, uint8_t hue);
/* Where a click landed. */
enum { LS_DUI_T_NONE, LS_DUI_T_HEAD, LS_DUI_T_ROW, LS_DUI_T_STRIP };
/* HEAD: *what is the column id. ROW: the list index (may be past the end).
   STRIP: -1 for a page up, +1 for a page down. */
int  ls_dui_table_hit(const ls_dui_table_t *t, int n, int col, int row, int *what);

/* -------------------------------------------------------------- one key -- */

/* "[Label]" on one row, in `hue`; greyed when `off`, lit when `on`. Answers
   the cells it took and fills `hit` (may be NULL). */
int  ls_dui_key(tui_surface *sf, tui_rect clip, int x, int y, const char *label, bool on, bool off,
                uint8_t hue, tui_rect *hit);

/* ------------------------------------------------- a menu, built by rows -- */

/* A popup with the storage for its rows: an app keeps one (in PSRAM) and
   fills it each time a menu comes down, so a label can be made on the spot. */
#define LS_DUI_MENU_ITEMS 40
typedef struct {
    ls_dui_popup_t pop;
    ls_dui_item_t items[LS_DUI_MENU_ITEMS];
    char label[LS_DUI_MENU_ITEMS][44], keys[LS_DUI_MENU_ITEMS][12];
    int n;
} ls_dui_menu_t;

void ls_dui_menu_begin(ls_dui_menu_t *m);
/* A row; NULL when the menu is full. `flags` as ls_dui_item_t's. */
ls_dui_item_t *ls_dui_menu_item(ls_dui_menu_t *m, const char *label, const char *keys, int id, int flags);
void ls_dui_menu_rule(ls_dui_menu_t *m);
void ls_dui_menu_open(ls_dui_menu_t *m, int x, int y, int bar, uint8_t hue);

/* ------------------------------------------------- an app's own menu bar -- */

/* The whole of an app's menu bar in one: its titles (then the desk's), the
   menu that is down, Alt+letter, the arrows between titles and the clicks.
   The app keeps one (in PSRAM), says how a menu is filled (`build`, called
   each time one comes down, with ls_dui_menu_item / _rule), draws the bar
   on its first row, the popup last of all, and hands keys and clicks to it
   first. A choice comes back as its id. */
#define LS_DUI_APPBAR_MAX 6
enum { LS_DUI_PASS = -5 };          /* not the bar's: the app goes on with it */
typedef struct {
    ls_dui_menu_t menu;
    const char *const *titles;
    int n;
    int16_t x[LS_DUI_APPBAR_MAX + 1];
    tui_rect row;
    uint8_t hue;
    void (*build)(ls_dui_menu_t *m, int which);
} ls_dui_appbar_t;

/* The bar on `row` (titles[0..n-1], then Desk, Window, Help where they fit). */
void ls_dui_appbar_draw(tui_surface *sf, tui_rect row, ls_dui_appbar_t *b, const char *const *titles, int n,
                        uint8_t hue, void (*build)(ls_dui_menu_t *m, int which));
/* The menu that is down, over everything: the frame's last draw. */
void ls_dui_appbar_popup(tui_surface *sf, tui_rect area, ls_dui_appbar_t *b);
/* Menu `which` down (keyboard or code). */
void ls_dui_appbar_open(ls_dui_appbar_t *b, int which);
/* A popup at x, y of the bar's kind, filled by build(m, which): the menu
   under the right button. */
void ls_dui_appbar_context(ls_dui_appbar_t *b, int which, int x, int y);
bool ls_dui_appbar_is_open(const ls_dui_appbar_t *b);
/* A key: a choice (id >= 0), LS_DUI_NONE when the bar used it, LS_DUI_PASS
   when it is the app's. Alt + the first letter of a title (or F10, the
   first title) opens its menu. */
int ls_dui_appbar_key(ls_dui_appbar_t *b, ls_tk_t k, char ch);
/* A click: the same answers. */
int ls_dui_appbar_tap(ls_dui_appbar_t *b, int col, int row);

/* ------------------------------------------------------- keys on a toolbar -- */

/* Where each key of a toolbar was drawn and the command it stands for. */
#define LS_DUI_HITS 28
typedef struct { tui_rect r[LS_DUI_HITS]; int16_t cmd[LS_DUI_HITS]; int n; } ls_dui_hits_t;

/* One key at x on `row`, recorded in `hits` unless `off`. Answers the cells
   to step on by (its width and a gap), 0 when it did not fit. */
int ls_dui_tool(tui_surface *sf, tui_rect row, int x, const char *label, int cmd, bool on, bool off, uint8_t hue,
                ls_dui_hits_t *hits);
/* The command under a click, -1 for none. */
int ls_dui_hits_at(const ls_dui_hits_t *hits, int col, int row);

/* ------------------------------------------------------- push buttons -- */

/* A push button on one row, the desk's own: " Label " on the scheme's
   Button face between a light end and a dark one; heavy ends on the
   default one, ends swapped (pressed in) when latched on, no face and the
   disabled ink when off; the pointer over it lights it. "&" before a letter
   marks the accelerator ("&Install"). `w` 0: as wide as the label and a
   cell of padding each side; else at least that, the label centred.
   Answers the cells it took; `hit` (may be NULL) gets its rect. */
/* LS_DUI_B_FRAME: a button with a free row above and below it, which get
   its top and bottom lines: a whole raised rectangle (dialog buttons).
   LS_DUI_B_BASE: only the row below is free and takes the bottom line (a
   toolbar under the menu bar: the toolbar and its shadow are two rows). */
enum { LS_DUI_B_DEFAULT = 1, LS_DUI_B_ON = 2, LS_DUI_B_OFF = 4, LS_DUI_B_FOCUS = 8, LS_DUI_B_FRAME = 16,
       LS_DUI_B_BASE = 32 };
int ls_dui_button(tui_surface *sf, tui_rect clip, int x, int y, int w, const char *label, int flags,
                  tui_rect *hit);
/* The width ls_dui_button takes for `label` with `w` 0. */
int ls_dui_button_width(const char *label);
/* A toolbar button at x on `row`, recorded in `hits` unless off. Answers
   the cells to step on by (its width and a gap: one cell, two with
   LS_DUI_B_FRAME / _BASE), 0 when it did not fit. The toolbar form of
   ls_dui_tool; `row` is the label row, the edge rows are found from it. */
int ls_dui_tbtn(tui_surface *sf, tui_rect row, int x, const char *label, int cmd, int flags,
                ls_dui_hits_t *hits);
/* An etched upright rule between groups of toolbar buttons at x: answers
   the cells it took (2: the rule and a gap). */
int ls_dui_tsep(tui_surface *sf, tui_rect row, int x);
/* Dialog buttons in a row, right aligned on `row` with one-cell gaps, every
   one at least `minw` wide (Win98's OK / Cancel width): labels[i] gets
   command cmd0 + i; `def` is the default one (-1 none); `off` a bit per
   button that is greyed; `flags` go to every one (LS_DUI_B_FRAME: two
   cells between). Answers the x of the leftmost button. */
int ls_dui_buttons(tui_surface *sf, tui_rect row, const char *const *labels, int n, int def, uint32_t off,
                   int minw, int flags, int cmd0, ls_dui_hits_t *hits);

/* ------------------------------------------------------ art on glass -- */

/* Custom art made for the handheld's black screen (icons, dials, scenes,
   graphs, maps) never sits on the scheme's face: it goes on black glass,
   where the desk keeps its literal inks (ls_ink_keep). ls_dui_art puts a
   sunken glass frame round `inside` (one cell out on every side) and
   answers `inside`, black and kept. ls_dui_art_ground keeps `r` black
   with no frame, for art that already sits in a section of its own (a
   tile, a well's corner). Draw the art with literal TUI_ATTR colours, not
   ls_ink roles: a role is the scheme's and would change from scheme to
   scheme. Labels that belong to the art go on the glass, in its inks. */
tui_rect ls_dui_art(tui_surface *sf, tui_rect inside);
tui_rect ls_dui_art_ground(tui_surface *sf, tui_rect r);
/* The one place art is named to the desk: `r` (cleared to black when
   `clear`) is kept black glass, which the desk copies with the art's own
   colour numbers and no scheme mapping (in the mono schemes too: Amber's
   palette keeps the standard hues for art and folds only the rest), and
   until ls_dui_art_end the scheme's roles are off, so ls_ink / ls_ink_hue
   hand back the colours the art asks for. Nests. Every art helper
   (ls_dui_art*, ls_df_art_*, ls_dab_art_*, ls_compass_art_draw) goes
   through here. A no-op off the desk. */
void ls_dui_art_begin(tui_surface *sf, tui_rect r, bool clear);
void ls_dui_art_end(void);

/* ------------------------------------------------- progress and quiet -- */

/* A progress bar w cells wide at x, y: a sunken field whose done part
   (permille 0..1000) is a band in the selection colours, `text` (NULL: the
   percent) centred over it, each letter in the colours of the part it sits
   on. permille < 0: nothing known yet, an empty field with the text. */
void ls_dui_progress(tui_surface *sf, tui_rect clip, int x, int y, int w, int permille, const char *text);
/* An empty state inside a well or a page: `line` (and `sub`, may be NULL)
   centred in r, quiet, nothing else drawn. */
void ls_dui_empty(tui_surface *sf, tui_rect r, const char *line, const char *sub);
/* "Label:" right aligned in `lw` cells ending at x + lw - 1, then a
   sunken one-row field of `fw` cells (0: to r's right edge) holding
   `value` in `vattr`. Answers the field's inside. A form's row. */
tui_rect ls_dui_prop(tui_surface *sf, tui_rect r, int x, int y, int lw, const char *label,
                     const char *value, int fw, uint8_t vattr);

/* --------------------------------------- a handheld key row, desk form -- */

/* An app's row of ls_btn_t keys, as a desk program has them: one menu
   (`title`) on the app's own menu bar holding every key, and one toolbar of
   raised buttons under it with its shadow row; a key that does not fit the
   toolbar is still in the menu. Labels read "New note" for {"NEW","NOTE"},
   the key's letter marked. Answers the rows it took (3: bar, toolbar,
   shadow). A choice or a click answers the key's index in `b`; the input
   calls answer LS_DUI_NONE when they used the event, LS_DUI_PASS when not. */
#define LS_DUI_KEYS_MAX 12
typedef struct {
    ls_dui_appbar_t bar;
    ls_dui_hits_t hits;
    char lab[LS_DUI_KEYS_MAX][40];
    char sc[LS_DUI_KEYS_MAX][4];
    uint8_t off[LS_DUI_KEYS_MAX];
    int n;
} ls_dui_keys_t;
int  ls_dui_keys_draw(tui_surface *sf, tui_rect a, ls_dui_keys_t *k, const char *title, const ls_btn_t *b, int n,
                      uint8_t hue);
void ls_dui_keys_popup(tui_surface *sf, tui_rect area, ls_dui_keys_t *k);
int  ls_dui_keys_key(ls_dui_keys_t *k, ls_tk_t tk, char ch);
int  ls_dui_keys_tap(ls_dui_keys_t *k, int col, int row);

/* -------------------------------------------------------- selection bits -- */

static inline bool ls_dui_bit(const uint8_t *bits, int i) { return (bits[i >> 3] >> (i & 7)) & 1; }
static inline void ls_dui_bit_set(uint8_t *bits, int i, bool on)
{
    if (on) bits[i >> 3] |= (uint8_t)(1u << (i & 7));
    else bits[i >> 3] &= (uint8_t)~(1u << (i & 7));
}

#ifdef __cplusplus
}
#endif

#endif /* LS_TUI_HAS_COMPACT */
#endif /* LS_DESKUI_H */
