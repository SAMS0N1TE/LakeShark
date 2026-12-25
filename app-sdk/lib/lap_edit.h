/* A text box on the page: many lines, the cursor where a finger or the mouse
   puts it, wrapped to the box, with a keyboard to touch under it. It is the
   editor NOTES has (ls_textbuf.c, the same file the firmware builds), drawn
   with the app's own cells. Needs API 1.1, so it runs on older boards too.

   For one short line in the board's own window, lap_text_input is simpler.

       static char words[2048];                     // the app's, any size
       static lap_edit_t box;
       ...in enter(), or when a text is loaded:
       lap_edit_init(&box, words, sizeof(words), "first line\n");
       ...in draw():
       int rows = lap_edit_keyboard_rows(&box, w, h);        // 0 while it is away
       lap_edit_draw(&box, x, y, w, h - rows, LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK));
       lap_edit_keyboard(&box, x, y + h - rows, w, rows);
       ...in key() and touch(), after what the app wants for itself:
       return lap_edit_key(&box, k, ch);
       return lap_edit_touch(&box, col, row);

   box.buf.text is the text, box.buf.len its length, box.buf.dirty whether it
   changed since lap_edit_saved. Printable ASCII and new lines; a tab becomes
   two spaces. */
#ifndef LAP_EDIT_H
#define LAP_EDIT_H
#include <stdbool.h>
#include <stdint.h>
#include "lakeshark_app.h"
#include "ls_textbuf.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_EDIT_READ = 1,           /* to read: a tap scrolls nothing and types nothing */
       LAP_EDIT_ONE_LINE = 2 };     /* Enter is left to the app, new lines are not taken */
typedef struct {
    ls_textbuf_t buf;
    unsigned flags;
    bool keyboard;                  /* wanted; lap_edit_init: true */
    bool typed;                     /* a real keyboard typed since the last tap: the touch one stays away */
    bool full;                      /* the last key did not fit; false again after one that did */
    bool free_scroll;               /* the wheel moved the text away from the cursor */
    int16_t x, y, w, h;             /* the text, where it was last drawn */
    int16_t kx, ky, kw, krow;       /* the keyboard; krow 0: not shown */
    uint8_t layer, flash, flash_frames;
    bool once;                      /* one capital, then small letters */
} lap_edit_t;

/* `text` holds cap bytes with the last one 0, and stays the app's. initial
   may be NULL, or `text` itself for what is already in it. */
void lap_edit_init(lap_edit_t *e, char *text, int cap, const char *initial);
/* The text, its cursor and, when there is more than fits, a bar at the right. */
void lap_edit_draw(lap_edit_t *e, int x, int y, int w, int h, uint8_t attr);
/* True when the key was the box's: letters, Enter, Backspace, Delete, the
   arrows, Home, End, PgUp, PgDn and the wheel. BACK, TAB and F-keys are left
   to the app. */
bool lap_edit_key(lap_edit_t *e, lap_key_t k, char ch);
/* A tap: in the text it puts the cursor there and calls the keyboard up. */
bool lap_edit_touch(lap_edit_t *e, int col, int row);
/* Type `s` at the cursor. False, and nothing typed, when it does not fit. */
bool lap_edit_type(lap_edit_t *e, const char *s);
static inline void lap_edit_saved(lap_edit_t *e) { e->buf.dirty = false; }

/* Rows the keyboard takes at the bottom of a w x h space: 0 when it is not
   wanted, a real keyboard is typing, or its keys would be too small. */
int  lap_edit_keyboard_rows(const lap_edit_t *e, int w, int h);
void lap_edit_keyboard(lap_edit_t *e, int x, int y, int w, int rows);

#ifdef __cplusplus
}
#endif
#endif
