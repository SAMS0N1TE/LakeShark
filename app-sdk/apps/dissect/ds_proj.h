/* DISSECT projects: what a project holds, as plain data.
 *
 * A project is a folder on the card: its captures (<id>.txt and <id>.iq, or
 * one <id>.lsc) and the project file, which carries the name, the notes, the
 * listening settings, the captures with their real names, groups, stars and
 * notes, and the protocols with their field layouts.
 *
 * The project file is kept twice, as project.a and project.b. A save always
 * writes the older one and ends it with a checksum, so a power cut during a
 * save leaves the other one whole; the newest copy that checks out is read.
 *
 * Nothing here draws, waits or touches the card (ds_store.c does that), so
 * the host test covers all of it: bench/tests/test_ds_proj.c.
 */
#ifndef DS_PROJ_H
#define DS_PROJ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lap_sig.h"

#define PJ_CAPS     120         /* kept captures of one project: two files each, and the card lists 256 */
#define PJ_ROOM     (PJ_CAPS + 32)      /* and the ones only in memory */
#define PJ_GROUPS   16
#define PJ_PROTOS   16
#define PJ_FIELDS   16
#define PJ_NAME     24          /* a project's or a group's name, NUL included */
#define PJ_CAPNAME  20
#define PJ_CAPNOTE  96
#define PJ_NOTE     240
#define PJ_FOLDER   24
#define PJ_TEXT     (60u * 1024u)       /* the longest project file */
#define PJ_HEAD     640u        /* name, notes and counts sit in the first bytes */

enum {                          /* pj_cap_t.flags */
    PJ_STAR = 1u,
    PJ_BUNDLE = 2u,             /* one .lsc file in place of .txt and .iq */
    PJ_RAM = 4u,                /* not on the card: shown, never written */
    PJ_BARE = 8u,               /* found on the card; its facts are not read yet */
    PJ_KEPT_FLAGS = PJ_STAR | PJ_BUNDLE | PJ_BARE,
};

typedef struct {
    uint32_t id;                /* the file name, and the #number */
    uint8_t flags, group;       /* group: pj_group_t.id, 0 none */
    uint8_t mod;                /* LAP_SIG_*, 0 unknown */
    uint32_t baud_milli;
    uint64_t center_hz;         /* where the radio sat */
    int32_t offset_hz;          /* the signal, from there */
    uint32_t rate_hz, pairs;    /* its samples */
    uint32_t bits;
    uint32_t when;              /* local time in seconds since 1970, 0 unknown */
    char name[PJ_CAPNAME];
    char note[PJ_CAPNOTE];
} pj_cap_t;

typedef struct { uint8_t id, folded; char name[PJ_NAME]; } pj_group_t;

typedef struct {
    uint32_t id;
    uint8_t mod;
    uint32_t baud_milli;
    uint64_t center_hz;
    int8_t pick, guess;         /* LAP_SIG_CHAIN_*; pick -1: the guess is used */
    uint16_t manual;            /* bit f: field f was made or changed by hand */
    uint8_t nfield;
    char name[16];
    lap_sig_field_t field[PJ_FIELDS];
    char field_name[PJ_FIELDS][12];
} pj_proto_t;

typedef struct {
    uint64_t center_hz;         /* 0: none saved yet */
    uint32_t bandwidth_hz;
    int32_t gain_tenths_db;
    int16_t trigger_tenths_db;
    uint16_t pre_ms, hang_ms, max_ms;
    uint32_t min_us;
    char radio[16];
} pj_listen_t;

typedef struct {
    uint32_t gen;               /* of the copy this came from, 0 never saved */
    uint32_t used;              /* when it was last open; only orders the list */
    char name[PJ_NAME];
    char note[PJ_NOTE];
    pj_listen_t listen;
    int ncaps, ngroups, nprotos;
    pj_cap_t cap[PJ_ROOM];      /* oldest first */
    pj_group_t group[PJ_GROUPS];
    pj_proto_t proto[PJ_PROTOS];
} pj_t;

/* ---- the file ------------------------------------------------------------- */

/* The project as text, generation gen. Bytes written, 0 when it does not
   fit. Captures marked PJ_RAM are left out. */
size_t pj_write(const pj_t *p, uint32_t gen, char *out, size_t cap);
/* Reads what pj_write made. False, and *p left empty, when the text is cut
   short, changed or something else. text is taken apart on the way. */
bool pj_read(pj_t *p, char *text, size_t n);
/* The generation of a whole, unharmed file; 0 for anything else. */
uint32_t pj_check(const char *text, size_t n);
/* Which copy to read and which to write next, from both generations. */
int  pj_newest(uint32_t a, uint32_t b);         /* 0 a, 1 b, -1 neither */
/* The list of projects reads only the first PJ_HEAD bytes. */
typedef struct {
    uint32_t gen, used, max_id;
    int ncaps;
    uint64_t center_hz;
    char name[PJ_NAME], note[PJ_NOTE];
} pj_head_t;
bool pj_head(pj_head_t *h, char *text, size_t n);
/* Name, place and time out of a capture's own sidecar. */
bool pj_facts(pj_cap_t *c, const char *text, size_t n);

/* ---- what the card holds -------------------------------------------------- */

enum { PJ_F_INFO = 1, PJ_F_IQ = 2, PJ_F_BUNDLE = 4, PJ_F_PROJECT = 8 };
/* "3268.iq" -> PJ_F_IQ and 3268; 0 for a file DISSECT does not own. */
int  pj_file(const char *name, uint32_t *id);
/* Takes the folder's listing in: a capture the project does not know joins
   it (that is how captures from before there were projects come in), one
   whose files are gone leaves. whole false: the listing was cut off, so
   nothing leaves. Returns how many found no room. */
int  pj_reconcile(pj_t *p, int files, const char *(*name)(void *ctx, int i), void *ctx, bool whole);

/* ---- names ---------------------------------------------------------------- */

/* One line, no control characters, no spaces at the ends. False when
   nothing is left. */
bool pj_clean(char *out, size_t cap, const char *in);
/* A name FAT takes, from any text, cut to cap - 4 so a number fits after. */
void pj_fat(char *out, size_t cap, const char *in);
/* out as it is when taken() says it is free, else "out 2", "out 3" ... The
   extension, if any, stays at the end. */
bool pj_free_name(char *out, size_t cap, bool (*taken)(void *ctx, const char *name), void *ctx);
bool pj_same(const char *a, const char *b);     /* FAT does not tell a from A */

/* ---- captures and groups -------------------------------------------------- */

pj_cap_t *pj_cap(pj_t *p, uint32_t id);
pj_cap_t *pj_add(pj_t *p, uint32_t id);         /* NULL when full */
void pj_drop(pj_t *p, uint32_t id);
int  pj_kept(const pj_t *p);
pj_group_t *pj_group(pj_t *p, int id);
int  pj_group_add(pj_t *p, const char *name);   /* its id; the same name gives the same group; 0 full */
bool pj_group_name(pj_t *p, int id, const char *name);  /* false when another has it */
void pj_group_drop(pj_t *p, int id);            /* its captures stay, ungrouped */
pj_proto_t *pj_proto(pj_t *p, uint32_t id);
/* The place to store protocol id: its own, a free one, or the oldest that
   nobody worked on. NULL when all are worked on. */
pj_proto_t *pj_proto_slot(pj_t *p, uint32_t id);
void pj_proto_drop(pj_t *p, uint32_t id);
bool pj_proto_worked(const pj_proto_t *k);      /* named, given fields or a coding by hand */

/* ---- the list on the page -------------------------------------------------- */

enum { PJ_BY_TIME = 0, PJ_BY_NAME, PJ_BY_FREQ, PJ_BY_MOD, PJ_SORTS };
enum { PJR_NONE = 0, PJR_GROUP, PJR_CAP, PJR_PROTOS, PJR_PROTO };
typedef struct { uint8_t kind, depth; uint16_t count; uint32_t id; } pj_row_t;
#define PJ_ROWS (PJ_ROOM + PJ_GROUPS + PJ_PROTOS + 1)
/* Groups by name, each with its captures under it unless folded; then the
   captures in no group; then the protocols. Rows made. */
int  pj_rows(const pj_t *p, pj_row_t *out, int cap, int sort, bool reverse, bool protos_open);

/* ---- several at once ------------------------------------------------------- */

typedef struct { int n; uint32_t id[PJ_ROOM]; } pj_pick_t;
bool pj_picked(const pj_pick_t *s, uint32_t id);
void pj_pick(pj_pick_t *s, uint32_t id, bool on);
void pj_pick_sync(pj_pick_t *s, pj_t *p);       /* forgets what is gone */

/* ---- a finger on a list ---------------------------------------------------- */

/* A held finger picks the row under it and the list moves on when it gets to
   either end. In a list longer than its window a finger that moves at once
   scrolls instead; one that rested DS_HOLD_MS picks. */
#define DS_HOLD_MS 250u
#define DS_EDGE_MS 90u
enum { DS_SLIDE_NONE = 0, DS_SLIDE_WAIT, DS_SLIDE_PICK, DS_SLIDE_LET };
typedef struct {
    uint8_t mode;
    bool was, moved;            /* moved: off the row it came down on */
    int16_t x0, y0;
    uint32_t down_ms, edge_ms;
} ds_slide_t;
typedef struct {
    bool down;
    int x0, y0, x, y;           /* pixels: where it went down, where it is */
} ds_finger_t;
typedef struct {
    int x, y, w;                /* pixels of the rows on the screen */
    int row_h;                  /* pixels a row */
    int shown, total;           /* rows on the screen, rows in the list */
    bool across;                /* a drag sideways means something else here: only one up or down picks */
} ds_rows_t;
/* Once a frame. The row under the finger while it picks, else -1; *top moves
   at the ends. s->mode tells the caller what the finger is for:
   DS_SLIDE_PICK while it picks, DS_SLIDE_LET when it is someone else's. */
int  ds_slide(ds_slide_t *s, const ds_finger_t *f, const ds_rows_t *r, int *top, uint32_t now);

#endif /* DS_PROJ_H */
