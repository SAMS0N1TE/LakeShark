/* DISSECT projects on the card: opening, saving, copying and removing.
 *
 *   files/caps/                 Unsorted: where captures always were
 *   files/projects/<FOLDER>/    every other project
 *   files/exports/              what EXPORT writes
 *
 * One card job at a time and never a wait: st_tick() starts a job or looks
 * whether the last one is done, and returns. One request runs at a time; a
 * copy's files all land before the project that lists them is saved, and a
 * move removes the originals only after that, so a power cut at any point
 * can leave a file twice but never lose one.
 *
 * ds_core.c owns the captures in memory and gives this its hooks; the host
 * test (bench/tests/test_ds_store.c) gives it others and a card of its own.
 */
#ifndef DS_STORE_H
#define DS_STORE_H

#include "ds_proj.h"

#define ST_ROOT     "/sdcard/apps_data/dissect/files"
#define ST_PROJECTS 24

typedef struct {
    void (*fill)(pj_t *p);          /* a save is next: put in what changed in memory */
    void (*leave)(void);            /* the open project closes: forget its kept captures */
    void (*opened)(pj_t *p);        /* it is open: load its captures, take its settings */
    void (*gone)(uint32_t id);      /* this capture's files are not in the open project any more */
    void (*added)(uint32_t id);     /* a new one is */
    uint32_t (*new_id)(void);
    void (*seen_id)(uint32_t id);   /* ids up to here are taken */
    void (*say)(uint8_t level, const char *text);   /* DS_NOTE_* */
} st_hooks_t;

typedef struct { char folder[PJ_FOLDER]; pj_head_t head; } st_item_t;

/* folder: the project to open first, "" Unsorted. The app's folders exist. */
void st_start(const st_hooks_t *h, const char *folder);
/* The app closes: a last save goes out, nothing is waited for. */
void st_stop(void);
/* One step. may_start false: finish what runs, start nothing new. True when
   it did work in this step, false when it only waits. */
bool st_tick(bool may_start);
bool st_ready(void);                /* a project is open */
bool st_busy(void);                 /* a request waits or runs */
bool st_running(void);              /* the card is its alone until it is done */
/* "copying 3 of 12", or NULL. */
const char *st_progress(void);

pj_t *st_open_project(void);
const char *st_folder(void);        /* of the open project, "" Unsorted */
const char *st_dir(void);           /* its path */
void st_touch(void);                /* it changed: saved within moments */

/* The list, the latest one used first. */
int  st_items(void);
const st_item_t *st_item(int i);
int  st_item_of(const char *folder);
void st_scan(void);                 /* read it again */

/* Requests: 0 taken, <0 another one is under way. */
int  st_open(const char *folder);
int  st_new(const char *name);      /* makes it with the settings in use, and opens it */
int  st_save_as(const char *folder, const char *name);  /* copies a project, and opens the copy */
int  st_edit(const char *folder, const char *name, const char *note);   /* NULL: as it is */
int  st_delete(const char *folder); /* and every capture in it; not Unsorted */
/* Captures to another project (by folder, or by name to make it), or a copy
   within this one. group: a group of this project's when it stays here. */
int  st_transfer(const uint32_t *id, int n, const char *folder, const char *new_project, int group, bool move);
int  st_remove(const uint32_t *id, int n);
int  st_export(const uint32_t *id, int n);

#endif /* DS_STORE_H */
