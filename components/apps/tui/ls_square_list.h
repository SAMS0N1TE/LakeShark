/* The square glass's thumb keys and its list of things heard, for any app:
   no radio in here. */
#ifndef LS_SQUARE_LIST_H
#define LS_SQUARE_LIST_H

#include <time.h>
#include "ls_tui_ui.h"
#include "ls_drag_scroll.h"

/* A thumb key: an outline, its name and, with four rows, how the thing it
   opens stands. No fill: the glass behind it is the page's. */
#define LS_SQ_KEY_H 4
void ls_sq_key(tui_surface *sf, tui_rect r, const char *name, const char *now, uint8_t hue, bool on);

typedef struct { const char *label; uint8_t hue; bool on; int8_t id; const char *now; } ls_sq_key_t;
/* Where key `at` of n lands in r. */
tui_rect ls_sq_key_rect(tui_rect r, const ls_sq_key_t *k, int n, int at);
/* n keys across r; the id under a tap, or -1. */
void ls_sq_keys_draw(tui_surface *sf, tui_rect r, const ls_sq_key_t *k, int n);
int ls_sq_keys_hit(tui_rect r, const ls_sq_key_t *k, int n, int col, int row);

/* Everything a decoder heard, two rows each under a finger, newest first. With
   positions the page opens with where they are: north up, us in the middle,
   the rim the farthest one, beside a count of each kind. A finger held on the
   list moves *sel, and a key under it opens that one; NULL: only to be read. */
typedef struct {
    char name[24], right[24], line[160];
    const char *kind;
    uint8_t hue;
    double km, brg;             /* km < 0: no range */
} ls_sq_row_t;
typedef struct { const char *k; uint8_t hue; char v[48]; } ls_sq_kv_t;
typedef struct {
    ls_slide_pick_t drag;
    const char *open;             /* what OPEN is called here, NULL for OPEN */
    int sel, top, rows, count, h;      /* h: cells a row, more while there are few */
    tui_rect list, bar, free;     /* free: the rows with nothing in them */
    ls_sq_key_t key[3];
} ls_sq_list_t;
void ls_sq_list_draw(ls_sq_list_t *l, tui_surface *sf, tui_rect r, const char *title, const char *state, uint8_t hue,
                     int count, void (*get)(int i, ls_sq_row_t *out), const char *empty, int *sel);
/* The row under a tap, the one chosen for a tap on OPEN, or -1. */
int ls_sq_list_hit(const ls_sq_list_t *l, int col, int row);
/* One of them: its facts, its words, and NEWER / LIST / OLDER, which
   ls_sq_open_hit answers with -1, 0 and 1; anything else is 2. */
void ls_sq_open_draw(ls_sq_list_t *l, tui_surface *sf, tui_rect r, const char *title, uint8_t hue,
                     const ls_sq_kv_t *kv, int n, const char *text, int sel, int count);
int ls_sq_open_hit(const ls_sq_list_t *l, int col, int row);
/* The one unit setting (wd_units): miles until metric is chosen. */
bool ls_sq_miles(void);
/* "0.9 mi" or "1.4 km"; "8.7 mph" or "14 km/h". */
void ls_sq_range(char *out, size_t n, double km);
void ls_sq_speed(char *out, size_t n, double kmh);
/* "0.9 mi NW  3 min", or only the age with no range. */
void ls_sq_where(char *out, size_t n, double km, double brg, int64_t heard_us);
/* "7:33a" today, "Dec 21 7:33a" before that: local, short. */
void ls_sq_when(char *out, size_t n, time_t t);
void ls_sq_ago(int64_t ts_us, char *out, size_t n);

#endif /* LS_SQUARE_LIST_H */
