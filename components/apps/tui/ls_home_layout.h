/* HOME's directory as a tree: groups, folders in them, apps in those.

   The tree is text first. The built-in layout is a block of text, a saved
   one is the same text in NVS, and an exported one is the same text on the
   card, so a layout written on a PC, one built on the screen and the one
   that ships are read by one parser and can be swapped freely.

       # LakeShark HOME 1
       = RADIO|RF, SDR & decoding|@cat_radio|#yellow
        + RECEIVERS|Listen and decode
         p25
         fm
        > FREQ ANALYZER|subghz:1|@sweep
        freqs

   One leading space per level. `=` is a group, `+` a folder, `>` a link (a
   name and app:place, opening an app at one of its pages), anything else an
   app id. After the name, `|` separated: a subtitle, `@icon`, `#colour`, and
   `!user`, `!dev` or `!builtin`, which makes a group or folder the place apps
   the layout does not name are shown (store apps, SDK samples, built-ins).

   Nothing here knows which apps exist. HOME asks, and leaves out what is not
   in this build or not installed, so one layout serves every edition. */
#ifndef LS_HOME_LAYOUT_H
#define LS_HOME_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_HL_NAME   16      /* a group or folder name, NUL included     */
#define LS_HL_SUB    20      /* the line under it                          */
#define LS_HL_REF    32      /* an app id, or app:place for a link         */
#define LS_HL_NODES  200
#define LS_HL_GROUPS 9       /* F1-F9                                      */
#define LS_HL_DEPTH  3       /* folders in folders, under a group          */
#define LS_HL_TEXT   6144    /* the most a layout takes as text            */

typedef enum { LS_HL_FREE = 0, LS_HL_GROUP, LS_HL_FOLDER, LS_HL_APP, LS_HL_LINK } ls_hl_kind_t;
typedef enum { LS_HL_DROP_NONE = 0, LS_HL_DROP_BUILTIN, LS_HL_DROP_USER, LS_HL_DROP_DEV } ls_hl_drop_t;

typedef struct {
    uint8_t kind;            /* ls_hl_kind_t                               */
    uint8_t drop;            /* ls_hl_drop_t                               */
    uint8_t icon;            /* ls_icon_t, 0: the first app's              */
    uint8_t hue;             /* TUI_* colour, 0: the first app's           */
    int16_t parent;          /* node index, -1 for a group                 */
    int16_t order;           /* place among its siblings                   */
    char name[LS_HL_NAME];
    char sub[LS_HL_SUB];
    char ref[LS_HL_REF];
} ls_hl_node_t;

typedef struct {
    int16_t n;               /* nodes used, free ones included             */
    uint32_t gen;            /* bumped by every change                     */
    ls_hl_node_t node[LS_HL_NODES];
} ls_hl_t;

/* The layout that ships. */
extern const char LS_HL_DEFAULT_TEXT[];

void   ls_hl_default(ls_hl_t *l);
/* Replaces `l` only when the whole text reads; `err` says why not. */
bool   ls_hl_parse(ls_hl_t *l, const char *text, char *err, size_t err_cap);
/* The layout as text. Returns its length, or 0 when it does not fit. */
size_t ls_hl_write(const ls_hl_t *l, char *out, size_t cap);

/* Children of `parent` (-1: the groups) in order. */
int  ls_hl_children(const ls_hl_t *l, int parent, int16_t *out, int cap);
/* The node naming app `id`, -1 when the layout does not. */
int  ls_hl_find_app(const ls_hl_t *l, const char *id);
/* Where apps the layout does not name go: the marked group or folder, else
   the last group. -1 only for an empty layout. */
int  ls_hl_drop(const ls_hl_t *l, ls_hl_drop_t d);
/* 0 for a group, 1 for what is directly in one. */
int  ls_hl_depth(const ls_hl_t *l, int node);
bool ls_hl_is_container(const ls_hl_t *l, int node);
/* Is `node` inside `ancestor` (or the same node)? */
bool ls_hl_within(const ls_hl_t *l, int node, int ancestor);

/* Edits. Each returns false and changes nothing when it cannot. */
/* To the end of `parent`. A group stays a group (parent must be -1). */
bool ls_hl_move(ls_hl_t *l, int node, int parent);
/* One place earlier (-1) or later (+1) among its siblings. */
bool ls_hl_shift(ls_hl_t *l, int node, int dir);
int  ls_hl_add_folder(ls_hl_t *l, int parent, const char *name);
int  ls_hl_add_group(ls_hl_t *l, const char *name);
int  ls_hl_add_app(ls_hl_t *l, int parent, const char *id);
/* A folder or group: what was in it moves up to where it stood. A group
   must be empty, and the last group stays. */
bool ls_hl_remove(ls_hl_t *l, int node);
bool ls_hl_rename(ls_hl_t *l, int node, const char *name);

/* Icon names for the text form, both ways. */
int         ls_hl_icon_by_name(const char *name);
const char *ls_hl_icon_name(int icon);

#ifdef __cplusplus
}
#endif

#endif /* LS_HOME_LAYOUT_H */
