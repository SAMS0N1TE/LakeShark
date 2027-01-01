/* DISSECT's FILES page: the open project's captures, groups and protocols,
 * and the projects themselves. One set of pieces for the handheld page and
 * the desk window's full view. */
#ifndef DS_FILES_H
#define DS_FILES_H

#include "ds_touch.h"

/* The page in x, y, w, h. bar: the keys files_bar lists are drawn here too,
   with CLOSE (the desk window has no bar of its own). */
void files_draw(int x, int y, int w, int h, bool bar);
/* The bar's keys; returns how many. */
int  files_bar(lap_btn_t *keys);
bool files_key(lap_key_t key, char ch);
bool files_touch(int col, int row);
bool files_take_close(void);            /* CLOSE was pressed */
void files_leave(void);                 /* the page is turned away from */

/* LISTEN's captures: what else can be done with the picked one, in the tray. */
void files_capture_tray(void);

#endif /* DS_FILES_H */
