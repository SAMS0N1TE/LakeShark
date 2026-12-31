/* A list you pick one thing out of. */

#ifndef LS_PICKER_H
#define LS_PICKER_H

#include <stdbool.h>

#include "ls_tui.h"
/* ls_tk_t, which is the router's key enum and lives with the router. */
#include "ls_tui_screen.h"
#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forty-eight is what a screenful can usefully carry: past that nobody is
   reading a list, they are hunting one, and hunting is what the filter is
   for. The caller's own limit is usually smaller. */
#define LS_PICKER_MAX     48
#define LS_PICKER_TEXT    32
/* Wide enough to say something. At sixteen every detail on every menu
   was cut mid-word - "Find what is transmitting" reached the screen as
   "Find what is tr" - which is worse than no detail at all, because a
   sentence that stops halfway reads as a fault. The row still declines
   to draw a detail that will not fit the frame, so a narrow screen
   loses the explanation rather than the label. */
#define LS_PICKER_DETAIL  40

/* The index the item was ADDED at, not its position in the list as filtered
   or sorted for display. The caller's array is the thing it wants back, and
   a filter that renumbered the answer would be a trap laid for whoever adds
   the second caller. */
typedef void (*ls_picker_done_t)(int index);

/* Open it empty, then fill it. */

void ls_picker_open(const char *title, ls_picker_done_t on_done);

bool ls_picker_add(const char *label, const char *detail);

/* What to say when the list came out empty. A picker with no rows and no
   sentence reads as a fault; this is the difference between "there is
   nothing here" and "something went wrong". */
void ls_picker_empty_reason(const char *why);

/* A line or two under the title, until the list is opened again: what the
   last choice could not do, for a list that reopens to say so. */
void ls_picker_note(const char *text);

/* Put the cursor on the row added at `index`, so a list reopened in place
   keeps it where it was. */
void ls_picker_select(int index);
/* A named section of choices, applied to the last entry added. Names
   are borrowed until close. A single entry remains directly tappable. */
void ls_picker_group(const char *name);
/* Settings have live values. A choice list has one filled selection. */
void ls_picker_options(int depth, bool settings);
/* What a key does, which is its colour: cyan sets a value or a switch,
   magenta opens a list, yellow does something now, red erases or resets,
   grey only shows something. BACK alone is green. A sheet puts its rows in
   this order. A row nobody named is one of the choices in a list, cyan. */
typedef enum {
    LS_PICK_SET, LS_PICK_SWITCH, LS_PICK_INFO, LS_PICK_OPEN, LS_PICK_DO, LS_PICK_ERASE
} ls_pick_kind_t;
void ls_picker_kind(int row, ls_pick_kind_t kind, bool active);
/* The kind of the last row added, in a list an app fills by hand. The rows
   are put in the order above; `index` stays the order they were added in. */
void ls_picker_as(ls_pick_kind_t kind);
uint8_t ls_picker_hue(ls_pick_kind_t kind);
void ls_picker_swipe(int dx, int dy);
int ls_picker_tray_top(void);
void ls_picker_pull(int dy, int finger, bool lift, int ch);
void ls_picker_panel(tui_surface *sf, tui_rect area);
/* The index (as added) of the row the cursor is on, -1 when none shows. */
int  ls_picker_current(void);

/* Say something else beside the row added at `index`, for a list whose
   values change while it is up. */
void ls_picker_set_detail(int index, const char *detail);
/* The row added at `index` cannot be used now: a square face dims it. */
void ls_picker_off(int index, bool off);

/* For a list opened from another list: a BACK button beside CLOSE, and ESC
   (or BACKSPACE with nothing typed) goes back instead of shutting. The list
   is closed before `on_back` runs, so it can open the one it came from.
   ls_picker_open clears it. */
void ls_picker_back(void (*on_back)(void));
bool ls_picker_has_back(void);
/* Row `index` is a level: its value is drawn between a < and a > that a tap
   steps down and up, as LEFT and RIGHT do while the row is selected. The
   list stays up; `on_step` is handed the row and -1 or +1. ls_picker_open
   clears every row's. */
void ls_picker_stepper(int index, void (*on_step)(int index, int dir));
/* A setting whose choices are words: LEFT and RIGHT step it, and its key
   takes one column with no arrows of its own. */
void ls_picker_stepper_words(int index, void (*on_step)(int index, int dir));
/* Optional menu navigation for LEFT/RIGHT on rows without value steppers. */
void ls_picker_navigation(void (*navigate)(int index, int dir));
/* Keep cursor, page and filter while a switch callback updates details. */
void ls_picker_keep_open(void);
void ls_picker_close(void);
bool ls_picker_active(void);
bool ls_picker_filtered(void);   /* letters are typed over the list */
void ls_picker_forget(void);   /* closed: lets go of the last owner's functions */
/* Whether the list up now is the one opened with `on_done`. */
bool ls_picker_is(ls_picker_done_t on_done);

bool ls_picker_key(ls_tk_t key, char ch);
bool ls_picker_touch(int col, int row);
/* Keep the app above a bottom list interactive. The owner supplies the list
   rectangle each draw and the ink of each unfiltered item (-1 for the title).
   Reset on open. */
void ls_picker_dock(tui_rect area);
/* Optional instrument header; reset on open. Enables generous level keys. */
void ls_picker_header(void (*draw)(tui_surface *, tui_rect));
void ls_picker_fixed_rows(void); /* use normal touch height even with a short list */
bool ls_picker_docked(void);
/* First row of keys on the last rendered tray, after the title and grip. */
int ls_picker_body_top(void);
#ifndef ESP_PLATFORM
void ls_picker_draw(tui_surface *sf, tui_rect area);
#endif
/* Optional read-only context art beside/below the rows; reset by open.
 * Never receives a touch target and must not perform I/O or allocate. */
void ls_picker_preview(void (*draw)(tui_surface *, tui_rect));

/* The list's owner may show it as a form of its own while the desk draws
   it in a window (OPTIONS as a standard dialog): the form draws and takes
   the keys and the taps instead of the list. Set after ls_picker_open;
   ls_picker_open and ls_picker_close forget it. NULL: the list. */
typedef struct {
    void (*draw)(tui_surface *sf, tui_rect area);
    bool (*key)(ls_tk_t key, char ch);
    bool (*touch)(int col, int row);
} ls_picker_form_t;
void ls_picker_form(const ls_picker_form_t *form);
/* Custom tray forms use the same option callbacks and return stack. */
void ls_picker_choose(int index);  /* negative goes back */

#ifdef __cplusplus
}
#endif

#endif /* LS_PICKER_H */
