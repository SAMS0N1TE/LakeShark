# A text box on the page

`lap_edit.h` is a library for text of more than one line: a cursor where a
finger or the mouse puts it, word wrap, and a keyboard to touch under it. It is
the editor the board's NOTES has (`ls_textbuf.c`, one file for both). It is
compiled into the app and needs API 1.1, so it runs on older firmware too.

For one short line, `lap_text_input` opens the board's own window and is less to
write.

```c
#include "lap_edit.h"

static char words[2048];                    /* yours, any size */
static lap_edit_t box;

static void enter(void) { lap_edit_init(&box, words, sizeof(words), "Milk\n"); }

static void draw(void)
{
    const int w = lap_cols(), h = lap_rows(), keyboard = lap_edit_keyboard_rows(&box, w, h);
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    lap_edit_draw(&box, 0, 0, w, h - keyboard, LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK));
    lap_edit_keyboard(&box, 0, h - keyboard, w, keyboard);
}

static bool key(lap_key_t k, char ch) { return lap_edit_key(&box, k, ch); }
static bool touch(int col, int row) { return lap_edit_touch(&box, col, row); }
```

- `box.buf.text` and `box.buf.len` are the text. `box.buf.dirty` is true from the
  first change until `lap_edit_saved(&box)`.
- Printable ASCII and new lines go in; a tab becomes two spaces and other
  characters are left out. What does not fit whole is not taken, and `box.full`
  says so until the next key that is.
- The keyboard goes away while a real one types and comes back with a tap in the
  text. `lap_edit_keyboard_rows` answers 0 then, and where its keys would be too
  small to hit. Set `box.keyboard` to false to put it away.
- BACK, TAB and the F-keys are left to the app.
- `box.flags = LAP_EDIT_READ` shows a long text to read, with the wheel, the
  arrows and the bar at the right. `LAP_EDIT_ONE_LINE` leaves Enter to the app.
  Set the flags before `lap_edit_init`, which keeps them.
- `lap_edit_type(&box, "...")` types a whole piece at the cursor, or nothing when
  it does not fit.
