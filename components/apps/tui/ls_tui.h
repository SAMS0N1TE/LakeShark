

#ifndef LS_TUI_H
#define LS_TUI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "tuilib/tui_core.h"
#include "ls_font.h"

/* Allocate the grids for a logical screen size. The caller owns the rotation,
   so pass landscape as (1232, 568) and portrait as (568, 1232); this file asks
   nothing of LVGL. Returns false when the panel is unavailable or memory is
   short. */
bool ls_tui_begin(int screen_w, int screen_h);
void ls_tui_end(void);

/* The surface widgets draw into. NULL before begin(). */
tui_surface *ls_tui_surface(void);

/* Grid size in cells, and the cell size in pixels. */
void ls_tui_geometry(int *cols, int *rows, int *cell_w, int *cell_h);

/* The glass in millimetres: a fingertip is the same size on every board, a row
   is not. `dpi` is the panel's (0 leaves it as it is); the rows that cover at
   least `tenths` of a millimetre, with the font in use. */
void ls_tui_set_dpi(int dpi);
int  ls_tui_rows_mm(int tenths);

/* Draw the desktop pointer over the current frame at this cell. */
void ls_tui_pointer_overlay(int col, int row);

/* Diff back against front, blit the cells that differ, copy back to front.
   Returns the number of cells actually redrawn, which is the number that
   matters: it is what separates this from a full repaint. */
int ls_tui_present(void);
/* Slide controls (ls_slide.h), on the boards that have them: present into
   another picture, with rows() told what changed; NULL is the panel again. */
void ls_tui_set_target(uint16_t *pixels, void (*rows)(int y0, int y1));
/* The glass already shows these cells: the next present starts from them. */
void ls_tui_front_set(const tui_cell *cells);
void ls_tui_front_set_rect(const tui_cell *cells, tui_rect r);
int ls_tui_turned(int *w, int *h);
bool ls_tui_paint_cells(uint16_t *px, int w, int h, const tui_cell *back, tui_cell *front, tui_rect r, int *y0, int *y1);
uint16_t ls_tui_ink565(int colour);
/* Dark glass with nothing behind it, as this panel shows it. */
uint16_t ls_tui_glass565(void);
#if defined(LS_SWIPE_TRIAL)
/* The status bar looks like the front of the drop-down: its glass, its line,
   the bar to pull it by. is_glass: that is what is on the panel now. */
void ls_tui_bar_glass(bool on);
bool ls_tui_bar_glass_on(void);
bool ls_tui_bar_is_glass(void);
#endif
void ls_tui_inset(int *ox, int *oy);
/* Words on a picture (ls_sheet.h), its own pixels left between the letters. */
struct ls_sheet;
void ls_tui_letters(const struct ls_sheet *s, int x, int y, const tui_cell *cells, int n, uint16_t ink);

/* How many presents have finished, for anything that wants to line its own
   cache-off work up with the screen's frames. */
uint32_t ls_tui_present_count(void);

/* True when the last present changed nothing on the glass (no cell drawn,
   no row sent): the frame was identical to the one before. */
bool ls_tui_present_clean(void);

/* 'tui idle why': print the last few presents that changed the glass. */
void ls_tui_changes_print(void);

/* Force the next present to redraw every cell. */
void ls_tui_invalidate(void);
void ls_tui_shell_handle(bool show);

typedef struct {
    uint32_t tray_us, copy_us, write_us, present_us;
    uint16_t rows;
    bool moving, frozen;
} ls_tui_tray_cost_t;
void ls_tui_tray_note(uint32_t draw_us);
ls_tui_tray_cost_t ls_tui_tray_cost(void);
void ls_tui_tray_fast(bool enabled);
/* Before drawing the app, reuse its last presented underlay during a pull.
   A fresh app draw saves its underlay before adding tray cells. */
bool ls_tui_tray_freeze(tui_surface *sf, tui_rect area, const void *owner, bool moving);
void ls_tui_tray_save(void);
/* The rows whose shown cells changed since the last call, one bit a row
   (bit r&7 of rows[r>>3]); false when anything may have changed (a new grid,
   an invalidate) and the caller must look at every row. Clears the record.
   UI task only: the remote feed's capture is the one caller. */
bool ls_tui_front_rows_take(uint8_t *rows, size_t bytes);
void ls_tui_invalidate_stats(uint32_t *n, void **by);   /* count since last call, last caller */

/* No glass (a screen that is only a terminal): present keeps the cells and
   draws no pixels. Turning pixels back on repaints everything. */
void ls_tui_set_pixels_off(bool off);
bool ls_tui_pixels_off(void);

/* Sub-cell graphics. Put one of these in a cell's `ch` and the blitter
   draws it as filled rectangles instead of looking up a glyph - cheaper than a
   character and exact at the pixel. Quadrants double both resolutions, so a
   115x27 grid plots a 230x54 image. */
#define LS_TUI_QUAD(tl, tr, bl, br)     ((char)(0x80 | ((tl) ? 1 : 0) | ((tr) ? 2 : 0) |                    ((bl) ? 4 : 0) | ((br) ? 8 : 0)))
#define LS_TUI_BLOCK_FULL   LS_TUI_QUAD(1, 1, 1, 1)
#define LS_TUI_BLOCK_UPPER  LS_TUI_QUAD(1, 1, 0, 0)
#define LS_TUI_BLOCK_LOWER  LS_TUI_QUAD(0, 0, 1, 1)
#define LS_TUI_BLOCK_LEFT   LS_TUI_QUAD(1, 0, 1, 0)
#define LS_TUI_BLOCK_RIGHT  LS_TUI_QUAD(0, 1, 0, 1)
/* Sextants: the same two colours, but two across and three down, so half
   again the vertical resolution and dots nearly square on this font. Bit
   (row * 2 + col), rows from the top. The printable stand-in is '#'. */
#define LS_TUI_SEXT(bits)   ((char)(0xC0 | ((bits) & 0x3F)))
/* A key caption keeps its byte glyph. The face colour is the background
   nibble, at quarter intensity unless reversed. A pair of cells can show
   the two halves of one centred glyph, each independently repaintable. */
enum { LS_FACE_TEXT = 0x4000, LS_FACE_TOP = 0x4100, LS_FACE_BOTTOM = 0x4200 };
/* A caption starting partway into a cell. Store both printable ASCII
   neighbours so the dirty-cell renderer can redraw either half alone. */
enum { LS_FACE_PAIR = 0x8000, LS_FACE_STEP = 96 * 96, LS_FACE_END = LS_FACE_PAIR + 3 * LS_FACE_STEP };
static inline bool ls_tui_caption_pair(int16_t ch)
{
    return (uint16_t)ch >= LS_FACE_PAIR && (uint16_t)ch < LS_FACE_END;
}
static inline int16_t ls_tui_caption_byte(int16_t ch)
{
    if (ls_tui_caption_pair(ch)) return 32 + ((uint16_t)ch - LS_FACE_PAIR) % 96;
    if (ch < LS_FACE_TEXT || ch >= LS_FACE_BOTTOM + 256) return ch;
    return ch >= LS_FACE_BOTTOM ? ' ' : (uint8_t)ch;
}

#define LS_TUI_SHADE_25     ((char)0x90)
#define LS_TUI_SHADE_50     ((char)0x91)
#define LS_TUI_SHADE_75     ((char)0x92)
#define LS_TUI_SHADE_FULL   ((char)0x93)
#define LS_TUI_IMAGE_CELL   ((char)0xB0)
/* Caller-owned image behind IMAGE_CELL cells; normal text can cover it. */
void ls_tui_image(tui_rect cells, const uint16_t *src, int w, int h, uint32_t serial);
/* Right after ls_tui_image, on a full screen (ls_tui_screen_set_full): draw
   the picture as large as the glass takes it, shape kept, centred, black
   around it, past the margin the grid leaves for the round corners. It holds
   while the other cells are blank; glass marks still draw over it, and the
   cells given to ls_tui_image are where it goes when something else is up. */
void ls_tui_image_fit(void);
/* A scrolling picture kept as a ring, for a waterfall. Column x0 and row y0
   of `src` are the picture's left and top edges, and since the last call it
   has moved dx pixels left or dy pixels down (one or the other) with the new
   lines written where the ring starts over. With the same src, size and
   cells, and the picture 1:1 on the glass, a present moves the pixels already
   there and draws only the cells the new lines land in; otherwise it draws
   every image cell. */
void ls_tui_image_ring(tui_rect cells, const uint16_t *src, int w, int h,
                       int x0, int y0, int dx, int dy, uint32_t serial);
/* Whether this build draws image cells at all (false on a bench without a
   panel), so a renderer can choose cells before doing any pixel work. */
bool ls_tui_has_images(void);
/* Where the current ring picture starts in its source; 0, 0 for a plain one. */
void ls_tui_image_ring_offset(int *x0, int *y0);
/* UI-only cumulative ring steps. Epoch changes when old contents cannot be
   reused (new source/rectangle or an unknown/negative shift). */
/* A normal, contiguous picture with an absolute world-pixel origin. The
   epoch changes on zoom/style/source changes. This is feed metadata only;
   the panel continues to consume the ordinary RGB565 image. */
void ls_tui_image_pan(tui_rect cells,const uint16_t *src,int w,int h,uint32_t serial,
                      uint32_t epoch,int32_t left,int32_t top,uint16_t ground);
bool ls_tui_image_pan_state(uint32_t *epoch,int32_t *left,int32_t *top,uint16_t *ground);
bool ls_tui_image_ring_state(uint32_t *epoch, uint32_t *columns, uint32_t *rows);

/* Glass: draw this cell's glyph over the image instead of on its own
   ground. The glyph is inked in the attribute's foreground with a one pixel
   halo in its background, and the picture shows everywhere else. Marks last
   until the next ls_tui_image call, and a mark is ignored once the cell has
   been written with anything else, so a panel drawn over the map is solid.
   Outside the image rectangle a marked cell draws normally. */
void ls_tui_glass(int col, int row);
void ls_tui_put_glass(tui_surface *sf, tui_rect clip, int x, int y, int16_t ch, uint8_t attr);

/* For the screen recorder: the image as it was last handed over (false when
   there is none), and the glass marks as last presented, one bit per cell. */
bool ls_tui_image_now(tui_rect *cells, const uint16_t **src, int *w, int *h, uint32_t *serial);
const uint8_t *ls_tui_glass_now(size_t *bytes);
/* Exact glass coverage, including shape masks and crisp text, for a cell-feed
   viewer. UI task only, after present; packed as one 0..15 byte per pixel. */
bool ls_tui_glass_mask(uint16_t glyph, uint8_t *mask, bool *halo);
/* The desk copied a window's own surface `app` into the grid at `at` (grid
   cells, limited to `clip`) and changed its colours to the scheme's on the
   way. The glass marks and basemap cells the app recorded follow the copy:
   a glass cell is taken as copied (its ink and halo as the window shows
   them), and a basemap cell, drawn in the map's own colours, goes back to
   what the app drew. A cell the app drew over since recording is left as
   it is, so it stays solid. Without this every ring dot and name over a
   map in a light-faced window drew as an opaque block of the face. */
void ls_tui_follow_copy(const tui_surface *app, tui_rect at, tui_rect clip);

#define LS_TUI_TRACE(eighths) ((char)(0xA0 + (((eighths) < 1 ? 1 :                                               (eighths) > 8 ? 8 : (eighths)) - 1)))

/* Pick the face. The grid size follows from it, so this takes effect
   at the next begin(); call it before. Screens never see the cell size. */
void ls_tui_set_font(const ls_font_t *font);
/* Threshold glyph coverage at native pixels; useful for small outdoor text. */
void ls_tui_set_crisp_text(bool on);
bool ls_tui_crisp_text(void);

int ls_tui_font_count(void);

/* Which of them is wanted, and which one a running session started
   with. Setting it does not change a running session - the grid is fixed at
   ls_tui_begin - so ls_tui_begin reads it and the caller restarts. */
int  ls_tui_font_index(void);
void ls_tui_set_font_index(int index);
const ls_font_t *ls_tui_font_at(int index);
const char *ls_tui_font_label(int index);
const ls_font_t *ls_tui_font(void);

/* A camera hole in the glass, native portrait pixels. Zero radius: none.
   The grid keeps its full size; chrome lays itself out around the hole. */
void ls_tui_set_cutout(int cx, int cy, int radius);
/* The cells the hole covers in the current grid and rotation. False, and a
   zero rect, when there is no hole or it misses the grid. */
bool ls_tui_cutout(tui_rect *cells);
/* Keep the first content row below a camera that extends past the title. */
static inline tui_rect ls_tui_below_camera(tui_rect area)
{
    tui_rect h;
    if (area.h > area.w && ls_tui_cutout(&h) && h.y <= area.y &&
        h.y + h.h > area.y && h.y + h.h < area.y + area.h &&
        h.x < area.x + area.w && h.x + h.w > area.x) {
        area.h -= h.y + h.h - area.y;
        area.y = h.y + h.h;
    }
    return area;
}
/* Landscape handedness, default clockwise. Apply before begin for safe insets. */
void ls_tui_set_rotation_cw(bool clockwise);
/* How the grid sits on the native portrait framebuffer now: 0 portrait,
   1 landscape turned clockwise, -1 counter-clockwise. A viewer of the raw
   framebuffer turns its picture the same way to see the screen upright. */
int ls_tui_native_turn(void);
/* Told at every begin which board edge the content's top now faces, in
   screen axes (x right, y top): (0,1) portrait, (-1,0) clockwise landscape,
   (1,0) counter-clockwise. Instruments that point somewhere (the compass)
   use it so their heading matches the picture. */
void ls_tui_set_orientation_listener(void (*fn)(int ux, int uy));

/* The panel's corner radius in pixels, which is how far the grid has
   to stand off its corners and NOT how far it has to stand off its edges.
   Zero for a square panel. Takes effect on the next begin(). */
void ls_tui_set_corner_radius(int px);
int  ls_tui_corner_radius(void);
/* Pixels a glass with square corners keeps clear at its sides, and at its top
   and bottom. Nothing by default; takes effect on the next begin(). */
#define LS_TUI_EDGE_X 4
#define LS_TUI_EDGE_Y 8
void ls_tui_set_edge(int x, int y);

int  ls_tui_corner_pad(int row);

/* Convert a touch controller pixel - native panel orientation - into
   a grid cell. False when the pixel is outside the grid, including the inset
   margin, so a tap on a rounded corner is correctly nothing. */
bool ls_tui_pixel_to_cell(int native_x, int native_y, int *col, int *row);
/* The same pixel in logical pixels from the cell grid's top-left corner,
   cell (c, r) spanning c*cell_w and r*cell_h for every row but the bars.
   Not clipped: a finger dragged off the grid still has a position. */
bool ls_tui_pixel_to_grid(int native_x, int native_y, int *gx, int *gy);

/* Microseconds spent inside the last present, and cells drawn. */
void ls_tui_last_cost(uint32_t *us, int *cells);
/* Last present: image destination bytes (including moves), requested native
   row writeback bytes. Excludes cache-line rounding and panel scan traffic. */
void ls_tui_last_traffic(uint32_t *image_bytes, uint32_t *flush_bytes);
/* Since boot: image bytes copied, rows written back (bytes), ring moves on
   the glass, and time spent presenting. */
void ls_tui_traffic_totals(uint64_t *copy_bytes, uint64_t *flush_bytes,
                           uint32_t *shifts, uint64_t *present_us);
/* Slowest frame since the last call, then reset (console `display`). */
uint32_t ls_tui_max_cost_take(void);
/* The costliest present since the last call (which resets it): total time,
   cells drawn, the cache writeback's share, and coverage ramps rebuilt. */
void ls_tui_peak_cost(uint32_t *us, int *cells, uint32_t *sync_us, uint32_t *ramps);

void ls_tui_dump(void);
/* Copy between frames. The console prints the copy and frees it. */
typedef struct ls_tui_shot ls_tui_shot_t;
ls_tui_shot_t *ls_tui_shot_copy(void);
void ls_tui_shot_print(const ls_tui_shot_t *shot);
void ls_tui_remote_geometry(void);

/* ---------------------------------------------------- borrowed pixels -- */

/* End the outgoing screen's ownership before the next screen draws. */
void ls_tui_release_layers(void);

/* A rectangle of the grid whose pixels somebody else owns. */

/* A trace in panel pixels, for the spectrum over a waterfall. ls_tui_plot
   lends the caller the picture to fill, w x h pixels behind `cells`, or NULL
   when there is none; the cells it shows in carry TUI_PLOT in their face. It
   is kept as columns, not as pixels: no picture is stored, and a present
   paints only the cells where a column moved. */
typedef struct {
    int16_t top, end;     /* the line covers rows top..end-1, the fill the rest */
    int16_t peak, under;  /* the held peaks' line, rows peak..under-1           */
} ls_tui_plot_col_t;
typedef struct {
    ls_tui_plot_col_t *col;                     /* one for each pixel column    */
    uint16_t *line, *fill;                      /* their colour at each row     */
    uint16_t ground, grid, peak, mark_colour;
    int16_t grid_y[4];                          /* dotted level lines, -1 none  */
    int16_t dial, mark;                         /* pixel columns, -1 for none   */
    bool slim;                                  /* the mark is a dashed hairline */
    bool repaint;                               /* line[] or fill[] is new      */
} ls_tui_plot_t;
ls_tui_plot_t *ls_tui_plot(tui_rect cells, int w, int h);

/* Snapshot the clean basemap. Cells replaced by overlays retain the TUI theme.
 * NULL clears it on leave. Palette changes invalidate only basemap cells. */
void ls_tui_basemap(tui_surface *sf,tui_rect cells,const uint16_t palette[16]);

void ls_tui_reserve(tui_rect cells);
tui_rect ls_tui_reserved(void);

/* The surface now being drawn is not the grid: it is `sf`, whose cell (0,0)
   lands at grid cell (dx, dy) (the desk's window client). Rects given to
   ls_tui_image, ls_tui_image_ring, ls_tui_glass, ls_tui_put_glass,
   ls_tui_basemap, ls_tui_reserve and ls_tui_blit_rgb565 are in that surface's
   cells until it is set back with NULL. */
void ls_tui_set_origin(const tui_surface *sf, int dx, int dy);
void ls_tui_get_origin(int *dx, int *dy);

/* Push an image into a reserved rectangle. */

void ls_tui_blit_rgb565(tui_rect cells, const uint16_t *src,
                        int src_w, int src_h);

#ifdef __cplusplus
}
#endif

#endif /* LS_TUI_H */
