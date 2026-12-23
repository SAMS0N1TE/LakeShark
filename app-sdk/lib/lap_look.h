/* The board's own look for apps: the one-colour marks of the drop-down, its
   standing-bar pictures and its bar faders, drawn in the app's cells.

   Nothing here needs a firmware call newer than API 1.1, so an app that uses
   it still runs on an older board. All of it is for draw(), and follows the
   theme through the attribute it is given. */
#ifndef LAP_LOOK_H
#define LAP_LOOK_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_MARK_NONE = 0, LAP_MARK_SOUND, LAP_MARK_MUTED, LAP_MARK_SUN, LAP_MARK_MOON, LAP_MARK_LOCK, LAP_MARK_THEME,
       LAP_MARK_HOME, LAP_MARK_MESH, LAP_MARK_RADIO, LAP_MARK_GEAR, LAP_MARK_EDGE, LAP_MARK_GRID, LAP_MARKS };

/* A mark in line dots, as large as fits w x h cells, in the middle of them:
   3 x 2 beside a word, 8 x 5 on its own. */
void lap_look_mark(int x, int y, int w, int h, int mark, uint8_t attr);

/* A mark of your own, in strokes on a field 24 across and 24 down:
       static const lap_stroke_t KITE[] = { LAP_LINE(12, 3, 20, 11), LAP_ARC(12, 12, 6, 0, 180) };
       lap_look_strokes(x, y, 6, 4, KITE, 2, attr);                                      */
typedef struct { char kind; float a, b, c, d, e; } lap_stroke_t;
#define LAP_LINE(x0, y0, x1, y1)   { 'L', x0, y0, x1, y1, 0 }
#define LAP_ARC(x, y, r, from, to) { 'A', x, y, r, from, to }    /* degrees, clockwise from the right */
#define LAP_RING(x, y, r)          { 'A', x, y, r, 0, 360 }
void lap_look_strokes(int x, int y, int w, int h, const lap_stroke_t *s, int n, uint8_t attr);

/* The same subject in twelve standing bars, 12 x 8 cells. False for the marks
   that have none (LAP_MARK_SUN, LAP_MARK_EDGE). */
#define LAP_LOOK_BARS_W 12
#define LAP_LOOK_BARS_H 8
bool lap_look_bars(int x, int y, int mark, uint8_t attr);

/* A fader of lying bars, 0 to 100 from the bottom: `lit` below the value, its
   top bar in `tip`, the rest in `off`. lap_look_fader_at: the value of a row,
   for a finger on it. */
void lap_look_fader(int x, int y, int w, int h, int pct, uint8_t lit, uint8_t tip, uint8_t off);
int  lap_look_fader_at(int y, int h, int row);

#ifdef __cplusplus
}
#endif
#endif
