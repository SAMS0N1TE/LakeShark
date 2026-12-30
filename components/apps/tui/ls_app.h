/* The app directory. */

#ifndef LS_APP_H
#define LS_APP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "ls_tui_screen.h"

typedef enum {
    LS_APP_MAIN = 0,
    LS_APP_EXTRA,
    LS_APP_USER,
} ls_app_cat_t;

/* ------------------------------------------------- the app contract ---
 * Three questions every app answers at the point it is declared, because
 * answering them later means not answering them.
 *
 * What is this for, what does it keep, and does it care where it is.
 *
 * Before this, an app's whole self-description was one line of key hints and
 * a one-word tagline, the [?] overlay showed the same nine global keys in
 * every app, and the journal was reachable only from LORA LABS. An operator
 * could not find out what an app recorded without reading its source, and
 * nothing recorded a position unless it happened to go through ls_field.
 *
 * ls_app_register() refuses a descriptor without a doc, and
 * test_app_contract walks every registered app and fails the build if any of
 * the required answers is missing. That is what keeps this integrated at the
 * start rather than a field people forget. */

/* What an app puts in the journal. */
typedef enum {
    /* A viewer. Settings, diagnostics, the map: nothing observed, nothing
       worth keeping. Saying so is an answer, not an omission. */
    LS_APP_RECORDS_NOTHING = 0,
    /* The operator decides. A key or a button keeps the current observation. */
    LS_APP_RECORDS_MANUAL,
    /* It keeps observations as they arrive, without being asked. */
    LS_APP_RECORDS_AUTOMATIC,
} ls_app_records_t;

/* What an app does with position. Journal entries carry a fix already -
   ls_field_sample_t has gps_valid, lat, lon, alt_m and heading - so STAMPS
   costs an app nothing once it records at all. NAVIGATES is the stronger
   claim: position changes what the app does, not just what it wrote down. */
typedef enum {
    LS_APP_GPS_UNUSED = 0,
    LS_APP_GPS_STAMPS,
    LS_APP_GPS_NAVIGATES,
} ls_app_gps_t;

/* Keys are not here when the screen's .hint line lists them: the [?] overlay
   reads that same string. A screen whose bottom row carries live detail
   instead gives its keys in .keys, and only there. */
typedef struct {
    /* One or two sentences saying what the app is for, in the operator's
       terms and not the implementation's. Shown at the top of [?]. */
    const char *purpose;

    ls_app_records_t records;
    /* What one kept entry contains. Required unless RECORDS_NOTHING: an app
       that keeps something the operator cannot describe is keeping it for
       nobody. */
    const char *record_note;

    ls_app_gps_t gps;
    /* What position is used for. Required unless GPS_UNUSED. */
    const char *gps_note;
    /* The keys, when .hint is not them. NULL otherwise. */
    const char *keys;
} ls_app_doc_t;

typedef struct {
    const char *id;       /* stable and lower case: "p25", "fm"          */
    const char *name;     /* what the tab strip and the tile show        */
    const char *sub;      /* one short line under the name, may be NULL  */
    int         icon;     /* ls_icon_t                                   */
    uint8_t     hue;      /* TUI_* colour the tile is drawn in           */
    ls_app_cat_t cat;
    const ls_tui_screen_t *screen;

    bool (*live)(void);

    /* Required. See ls_app_doc_t: registration fails without it. */
    const ls_app_doc_t *doc;
    /* Optional selector for apps sharing one screen; called on the UI task. */
    void (*select)(const char *id);
    /* A card app's HOME group, LS_APP_GROUP_*; 0 is USER. Built-ins are
       placed by HOME's own layout. Last, so positional tables stay valid. */
    uint8_t group;
    /* The smallest client area, in cells, the app works at in a desk window
       (columns, rows). The desk opens it at the smallest size preset that is
       at least this, maximized when none is. 0: no minimum of its own (the
       desk's default preset). Additive, after group, for the same reason. */
    uint8_t desk_cols, desk_rows;
} ls_app_t;

/* The HOME groups an app from the card can ask for (LAP_GROUP_* and the
   .lsapp group= key use the same numbers). */
#define LS_APP_GROUP_RADIO  1
#define LS_APP_GROUP_FIELD  2
#define LS_APP_GROUP_SYSTEM 3
#define LS_APP_GROUP_USER   4

/* Registers the app and its screen together, so the two lists cannot get out
   of step. Returns the screen index, or one of the LS_APP_REG_* codes below.
   Descriptors must outlive the program: these are static tables, and for user
   apps they are entries in the loader's own bounded storage. */
int  ls_app_register(const ls_app_t *app);

/* How many apps the directory holds: the built-in ones (about 40) and the
   card's (LS_LAP_MAX_APPS). The card's share one screen, so this is not the
   screen table's size (LS_TUI_MAX_SCREENS). */
#define LS_APP_MAX 160   /* ~43 built-in + 96 card + 8 SD apps, with room */

/* Why a registration was refused. All negative, so `< 0` still means
   refused. */
#define LS_APP_REG_BAD_ARGS   (-1)  /* no descriptor, or no screen          */
#define LS_APP_REG_NO_DOC     (-2)  /* doc missing or incomplete            */
#define LS_APP_REG_DIR_FULL   (-3)  /* the app directory is full            */
#define LS_APP_REG_NO_SCREEN  (-4)  /* the screen table is full             */

/* A short phrase for `rc`, to append after "name: ". Never NULL. */
const char *ls_app_register_why(int rc);

/* UI task only, for installed user-app metadata. Shared screen stays registered. */
bool ls_app_update(const ls_app_t *app);
bool ls_app_unregister(const char *id);
int  ls_app_count(void);
const ls_app_t *ls_app_at(int index);
const ls_app_t *ls_app_by_id(const char *id);

/* Legacy IDs resolve to their registered app. Launch by ID to open the
   corresponding page, or request it before a desk/deferred launch. */
const char *ls_app_canonical_id(const char *id);
bool ls_app_open_id(const char *id);
/* A word for the app about to open ("load this one"); taken once. */
void ls_app_ask(const char *what);
bool ls_app_asked(char *out, int cap);
void ls_app_request_alias(const char *id);
typedef enum { LS_APP_PAGE_KEPT = 1, LS_APP_PAGE_BOOT_LOG, LS_APP_PAGE_RECEIVE } ls_app_page_t;
bool ls_app_take_page(ls_app_page_t page);
/* NULL query returns the legacy ID for layouts saved on older firmware. */
const char *ls_app_search_alias(const ls_app_t *app, const char *query);

/* Directory order: MAIN first in registration order, then EXTRA, then USER.
   `out` receives indices into ls_app_at(). Returns how many were written. */
int  ls_app_list(ls_app_cat_t cat, const ls_app_t **out, int cap);

/* The app whose screen is showing, or NULL. */
const ls_app_t *ls_app_current(void);

/* Open an app by index into ls_app_at(), playing its opening animation. */
void ls_app_open(int index);

#ifdef __cplusplus
}
#endif

#endif /* LS_APP_H */
