/* DISSECT: a finger on a list of small rows, rows of page keys, and the tray
 * of further actions. Shared by every page with a list.
 *
 * Rest a finger on a list (or, when all of it shows, just move it) and the
 * row under it is picked as it goes; lifting opens nothing. OPEN and the
 * other keys act on the picked row.
 */
#ifndef DS_TOUCH_H
#define DS_TOUCH_H

#include "ds_ui.h"
#include "ds_proj.h"
#include "lap_scroll.h"

typedef struct { ds_slide_t slide; lap_scroll_t scroll; int32_t seen; } ds_drag_t;     /* one per list, zeroed */
/* Call once a frame before the rows are drawn. The row a sliding finger is
   on, -1 none; *top follows a scroll. moving: do not pull the selection into
   view this frame. across: a drag sideways on these rows means something
   else, so only one up or down counts here, and it always picks. */
int  ui_list_finger(ds_drag_t *d, const ds_box_t *rows, int total, int *top, bool across, bool *moving);
void ui_list_stop(ds_drag_t *d);
/* Whether to pull the picked row (pick: any number that names it) into view:
   when another one is picked, so a list scrolled by finger stays there. */
bool ui_list_follow(ds_drag_t *d, int32_t pick, bool moving);
/* The same over something that is no list of rows: where the finger is once
   it rested or moved in b, false when it does not pick. */
bool ui_finger_over(ds_drag_t *d, const ds_box_t *b, int *col, int *row);
/* A finger slides through a list or just did: what it ends with is no tap
   and turns no page. */
bool ui_picking(void);
bool ui_list_moving(void);              /* picking or scrolling one */

typedef struct { const char *name, *value; char key; bool on, off; } ui_face_t;
#define UI_STRIP_MAX 8
typedef struct { ds_box_t box; int cols, n; char key[UI_STRIP_MAX]; } ui_strip_t;
/* n keys in rows of cols over x, y, w; each h rows tall (3 are 51 px). Rows
   used. */
int  ui_strip(ui_strip_t *S, int x, int y, int w, int h, int cols, uint8_t hue, const ui_face_t *f, int n);
/* The key there: its letter, ' ' one that is off or the gap, 0 not on it. */
char ui_strip_hit(const ui_strip_t *S, int col, int row);

/* The tray: up to seven actions over the lower part of the page, and BACK. */
void ui_tray_open(const char *title, int (*faces)(ui_face_t *f), void (*act)(char key));
bool ui_tray_up(void);
void ui_tray_close(void);
void ui_tray_draw(int x, int w, int bottom, uint8_t hue);
bool ui_tray_key(lap_key_t key, char ch);
bool ui_tray_touch(int col, int row);

#endif /* DS_TOUCH_H */
