/* breezy_tui core: rects, cells, surface, drawing primitives, diff renderer.
 * Terminal-free: everything here renders into in-memory cell grids and can
 * run under tests with no tty. See tui_term.h for the terminal backend. */
#ifndef TUI_CORE_H
#define TUI_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- colors / attributes (indices match VTERM_* in breezy_term) --- */
enum {
    TUI_BLACK = 0,
    TUI_RED,
    TUI_GREEN,
    TUI_YELLOW,
    TUI_BLUE,
    TUI_MAGENTA,
    TUI_CYAN,
    TUI_WHITE,
    TUI_BRIGHT = 8 /* OR into a color: TUI_WHITE | TUI_BRIGHT */
};

#define TUI_ATTR(fg, bg)  ((uint8_t)((((bg) & 0x0F) << 4) | ((fg) & 0x0F)))
#define TUI_ATTR_FG(a)    ((a) & 0x0F)
#define TUI_ATTR_BG(a)    (((a) >> 4) & 0x0F)
#define TUI_DEFAULT_ATTR  TUI_ATTR(TUI_WHITE, TUI_BLACK)

/* --- geometry --- */
typedef struct {
    int x, y, w, h;
} tui_rect;

tui_rect tui_rect_make(int x, int y, int w, int h);
tui_rect tui_rect_intersect(tui_rect a, tui_rect b);
bool tui_rect_contains(tui_rect r, int x, int y);
bool tui_rect_empty(tui_rect r);

/* --- cells and surface --- */
typedef struct {
    int16_t ch; /* legacy byte glyph or U+2800..U+28FF; grids live in PSRAM */
    uint8_t attr; /* (bg << 4) | fg, matches vterm_cell_t */
    uint8_t face; /* panel decoration in the former padding byte */
} tui_cell;

enum {
    TUI_FACE = 128, TUI_LEFT = 1, TUI_RIGHT = 2, TUI_TOP = 4, TUI_BOTTOM = 8,
    TUI_KEY_VALUE = 16, TUI_HALF_Y = 32, TUI_LIT = 64,
    TUI_TEXT = TUI_TOP | TUI_BOTTOM,
    TUI_DIAL = 64,  /* without TUI_FACE, low bits are a pixel within the cell */
    TUI_PAPER_LIGHT = 1, TUI_PAPER_MEDIUM = 2, /* text on the matching shade */
    /* A cell of ls_tui_plot: its glyph is only for a reader without pixels;
       with the second value the glyph is written over the plot. */
    TUI_PLOT = 32, TUI_PLOT_TEXT = 33
};

typedef struct {
    int w, h;
    tui_cell *back;  /* widgets draw here */
    tui_cell *front; /* what the terminal currently shows */
    int cursor_x, cursor_y;
    bool cursor_visible;
    int shown_cursor_visible; /* -1 until first present */
    int shown_attr;           /* SGR the terminal is left in; -1 = unknown */
} tui_surface;

/* Optional observer of dot strokes. Does not change any cell. Coordinates are
   in a canvas with dx by dy dots/cell; kind 0 begins a surface frame, kind 1
   records a segment, kind 2 marks its actually drawn dot (mask in x1).
   Returning false on a segment keeps its dots in the ordinary cell layer. */
typedef bool (*tui_stroke_hook_fn)(int kind, const tui_surface *sf, tui_rect area,
    int dx, int dy, int x0, int y0, int x1, int y1, uint8_t attr);
extern tui_stroke_hook_fn tui_stroke_hook;

/* Attach caller-provided storage (each grid w*h cells). No allocation here;
 * tui_init() in tui_term allocates once and calls this. Front buffer is
 * invalidated so the first present redraws everything. */
void tui_surface_setup(tui_surface *s, tui_cell *back, tui_cell *front,
                       int w, int h);

/* Clear the back buffer to spaces with TUI_DEFAULT_ATTR. */
void tui_frame_begin(tui_surface *s);

/* Whole surface as a rect (clip argument for full-screen drawing). */
tui_rect tui_surface_rect(const tui_surface *s);

/* --- drawing primitives, all clipped to `clip` ∩ surface --- */
void tui_put_char(tui_surface *s, tui_rect clip, int x, int y, char ch,
                  uint8_t attr);
/* `str` is UTF-8. The fonts are ASCII, so each character takes one cell:
   Latin letters with diacritics show as their base letter (ę -> e, Ł -> L),
   other complete UTF-8 characters as '?'. A byte that is not part of a
   complete sequence is drawn as it is: the TUI's own glyphs (ls_tui.h) use
   0x80..0xFF. Text from the air (mesh messages, node and network names)
   arrives as UTF-8. */
void tui_put_str(tui_surface *s, tui_rect clip, int x, int y, const char *str,
                 uint8_t attr);
/* The cell tui_put_str draws for the character at *p, advancing *p past it.
   Never reads past a NUL. */
char tui_utf8_fold(const char **p);
/* Cells tui_put_str uses for the first `n` bytes of `str` (stops at NUL). */
int tui_utf8_cells(const char *str, size_t n);
/* The same fold for one decoded codepoint; below U+0080 it is unchanged. */
char tui_fold_codepoint(uint32_t cp);
/* Fold a UTF-8 string to one ASCII byte per character, in place, so code
   that measures and cuts text by bytes (map labels) lines up with the cells.
   A sequence cut off at the end of the string is dropped. */
void tui_utf8_fold_str(char *s);
/* Cyrillic. tui_put_str draws a UTF-8 Cyrillic letter in one cell: a
   letter that looks exactly like a Latin one (A, the Cyrillic A) is that
   Latin byte, every other letter one of the bytes no TUI glyph uses
   (tui_cyr.h). tui_fold_codepoint and tui_utf8_fold stay ASCII-only. */
/* The cell byte for a codepoint: its Cyrillic cell, else the ASCII fold. */
char tui_cell_codepoint_byte(uint32_t cp);
/* UTF-8 to one byte a cell, Cyrillic included, so text measured and cut by
   bytes lines up with the cells. Returns the length written. */
size_t tui_utf8_to_cells(char *dst, size_t cap, const char *src);
/* The Cyrillic slot a cell holds (0..TUI_CYR_SLOTS-1), or -1, and the
   codepoint it draws (0 for none). */
int tui_cyr_slot(int ch);
uint32_t tui_cyr_slot_codepoint(int slot);
/* The cell tui_put_str draws for the text at *p, advancing *p past it. */
char tui_str_cell(const char **p);
void tui_fill(tui_surface *s, tui_rect r, char ch, uint8_t attr);
void tui_hline(tui_surface *s, tui_rect clip, int x, int y, int len, char ch,
               uint8_t attr);
void tui_vline(tui_surface *s, tui_rect clip, int x, int y, int len, char ch,
               uint8_t attr);
/* Single-line ASCII border (+-|) on the edge of r, optional title on the top
 * edge (NULL for none). Interior is not touched. */
void tui_box(tui_surface *s, tui_rect r, const char *title, uint8_t attr);

/* --- cursor --- */
void tui_cursor_set(tui_surface *s, int x, int y, bool visible);

/* --- diff renderer --- */
/* Byte sink; the terminal backend points this at a buffered stdout writer,
 * tests point it at a byte counter / capture buffer. */
typedef void (*tui_out_fn)(void *ctx, const char *bytes, size_t n);

/* Diff back vs front, emit minimal ANSI (cursor moves + SGR only on attr
 * change) into `out`, copy back to front. Returns bytes emitted. */
size_t tui_surface_present(tui_surface *s, tui_out_fn out, void *ctx);

#endif /* TUI_CORE_H */
