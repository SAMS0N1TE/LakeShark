/* The .lsr rule language of ROUTINES: one routine a file, one statement a
   line. A rule read and written back gives the same text, because the file
   is kept as its list of statements, comments and blank lines included.

   Everything a rule can say is a row of one table (rt_verb_t). The parser,
   the writer and the editor's word chips all read that table, so they cannot
   disagree. Pure C: no board calls, no allocation. */
#ifndef RT_LANG_H
#define RT_LANG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RT_STMTS_MAX  16            /* statements in a routine, notes not counted */
#define RT_NOTES_MAX  8             /* comment and blank lines */
#define RT_LINES_MAX  (RT_STMTS_MAX + RT_NOTES_MAX)
#define RT_ACTS_MAX   8             /* actions in one section */
#define RT_NAME_CAP   33
#define RT_TEXT_CAP   64
#define RT_FILE_MAX   2048          /* bytes of one .lsr file */
#define RT_NUMS       2

/* The kind of line. */
typedef enum {
    RT_WHEN, RT_IF, RT_DO, RT_ON_EXIT, RT_ELSE,
    RT_COOLDOWN, RT_HOURS, RT_RADIO, RT_ENABLED, RT_NOTE, RT_KINDS
} rt_kind_t;

/* What a verb may stand in. */
enum { RT_C_WHEN = 1, RT_C_IF = 2, RT_C_DO = 4, RT_C_OPT = 8,
       RT_C_ENDS = 16,              /* a trigger that has an end: ON EXIT works */
       RT_C_SCREEN = 32,            /* an action that takes the screen or a radio */
       RT_C_STOP = 64 };            /* RT_C_SCREEN, but only closes what is open */

typedef enum {
    RT_V_NONE,
    /* triggers, several also conditions */
    RT_V_BLE_SEEN, RT_V_BLE_GONE, RT_V_WIFI_SEEN, RT_V_WIFI_GONE, RT_V_WIFI_JOINED,
    RT_V_GPS_ENTER, RT_V_GPS_EXIT, RT_V_GPS_MOVED, RT_V_GPS_SPEED,
    RT_V_TIME_AT, RT_V_TIME_EVERY, RT_V_TIME_BETWEEN,
    RT_V_BOOT, RT_V_BATT_BELOW, RT_V_BATT_ABOVE, RT_V_CHARGING, RT_V_CARD_IN, RT_V_CARD_FREE,
    RT_V_DETECT, RT_V_P25_TG, RT_V_P25_EMERGENCY, RT_V_PAGE, RT_V_AIR_WITHIN, RT_V_AIR_SQUAWK,
    RT_V_MESH, RT_V_MESH_HEARD, RT_V_WX_ALERT, RT_V_PRESS_FALL, RT_V_APP_SAYS, RT_V_ROUTINE,
    /* conditions only */
    RT_V_INSIDE, RT_V_WIFI_VISIBLE, RT_V_BLE_NEAR, RT_V_DAY, RT_V_APP_IS, RT_V_VAR_IS,
    /* actions */
    RT_V_NOTIFY, RT_V_ALERT, RT_V_BEEP, RT_V_LOG, RT_V_OPEN, RT_V_HOME, RT_V_P25_PROFILE,
    RT_V_SWEEP_START, RT_V_SWEEP_STOP, RT_V_WAIT, RT_V_VAR_SET, RT_V_RUN, RT_V_APP_DO,
    /* options */
    RT_V_COOLDOWN, RT_V_HOURS, RT_V_RADIO, RT_V_ENABLED,
    RT_VERBS
} rt_verb_id_t;

/* Units of a number. The unit typed is kept, so 3mi stays 3mi. */
typedef enum { RT_U_NONE, RT_U_S, RT_U_MIN, RT_U_H, RT_U_PCT, RT_U_M, RT_U_KM, RT_U_MI, RT_U_FT,
               RT_U_MPH, RT_U_KMH, RT_U_KN, RT_U_CLOCK, RT_U_MB, RT_UNITS } rt_unit_t;
typedef struct { int32_t v; uint8_t unit; } rt_num_t;     /* v in tenths; a clock in minutes, a mask or id whole */

/* How a device was named. */
typedef enum { RT_BY_NAME, RT_BY_MAC, RT_BY_CAT } rt_by_t;

/* What a device can be, the words of `detect`. */
enum { RT_CAT_CAMERA = 1, RT_CAT_BODYCAM = 2, RT_CAT_FLOCK = 4, RT_CAT_AXON = 8, RT_CAT_TRACKER = 16,
       RT_CAT_DRONE = 32, RT_CAT_POLICE = 64, RT_CAT_ALL = 127 };
#define RT_CATS 7
const char *rt_cat_word(int bit);

typedef enum { RT_RADIO_ASK, RT_RADIO_TAKE, RT_RADIO_WAIT, RT_RADIO_SKIP } rt_radio_t;

typedef struct {
    uint8_t  kind;                  /* rt_kind_t */
    uint8_t  verb;                  /* rt_verb_id_t */
    bool     negate;                /* IF not ... */
    uint8_t  by;                    /* rt_by_t for a device */
    uint8_t  opts;                  /* bit n: the pattern's nth [ ] group is there */
    uint8_t  line;                  /* 1-based line in the file read */
    rt_num_t n[RT_NUMS];
    char     text[RT_TEXT_CAP];
} rt_stmt_t;

typedef struct {
    char      name[RT_NAME_CAP];
    uint8_t   lines;                /* used in st */
    rt_stmt_t st[RT_LINES_MAX];
} rt_routine_t;

typedef struct { int line; char msg[120]; } rt_err_t;     /* line 0: the file as a whole */

/* The table. `pat` is the words of the line after its keyword, with slots:
     $D device (address, "name" or a category)   $Q quoted text
     $N place, log or variable name  $A app id   $F file name
     $T clock    $U length of time   $P percent  $K distance  $S speed
     $H height above the sea   $M air pressure in millibars
     $V another app's word, app/word
     $R signal in dBm   $I whole number   $O squawk
     $C categories (one or more)     $W weekdays (one or more)
     $B on or off     $X yes or no   $Y ask, take, wait or skip
   and [ ] around a part that may be left out. */
typedef struct {
    uint8_t     id;
    uint8_t     ctx;
    const char *pat;
    const char *what;               /* what it does, for the picker, plain words */
} rt_verb_t;
const rt_verb_t *rt_verbs(int *count);
const rt_verb_t *rt_verb(int id);
const char *rt_kind_word(int kind);

/* Reads a file's text. False with the first problem in err (line number and
   plain words); name is still filled when that line was good, so a list can
   show which routine it is. */
bool rt_parse(const char *text, size_t len, rt_routine_t *out, rt_err_t *err);
/* Reads one line's words after its keyword, as the editor's typed line. */
bool rt_parse_line(const char *line, int kind, rt_stmt_t *out, rt_err_t *err);
/* Whole-routine rules (one WHEN, at least one DO, counts...). */
bool rt_check(const rt_routine_t *r, rt_err_t *err);

/* Writes the text; the length, or 0 when it does not fit. */
size_t rt_write(const rt_routine_t *r, char *out, size_t cap);
/* One statement without its keyword ("wifi seen \"HOME\""). */
size_t rt_write_clause(const rt_stmt_t *s, char *out, size_t cap);
/* One whole line, keyword included. */
size_t rt_write_line(const rt_stmt_t *s, char *out, size_t cap);

/* A statement as the parts a person can change, in the order they are
   written: one for each slot, and one for a [word] that is there or not. */
typedef struct {
    char    words[24];              /* the words before it: "ble seen", "for", "moving" */
    char    slot;                   /* the pattern's letter; 0 a word alone */
    uint8_t num;                    /* which n[] */
    int8_t  group;                  /* its bit in opts, -1 always there */
    bool    on;
    char    value[RT_TEXT_CAP + 4];
} rt_piece_t;
#define RT_PIECES 5
int  rt_pieces(const rt_stmt_t *s, rt_piece_t *out, int cap);
/* Puts typed text in one part; false with why, and `s` as it was. */
bool rt_piece_set(rt_stmt_t *s, const rt_piece_t *q, const char *text, rt_err_t *err);

/* A new statement with sensible values in its slots, for the editor. */
void rt_stmt_new(rt_stmt_t *s, int kind, int verb, bool imperial);
void rt_new(rt_routine_t *r, const char *name);

/* Editing. Sections: 0 the DO lines, 1 ON EXIT, 2 ELSE. */
int  rt_section_of(const rt_routine_t *r, int index);     /* -1 not an action */
int  rt_find(const rt_routine_t *r, int kind);            /* index, or -1 */
int  rt_count(const rt_routine_t *r, int kind);
bool rt_add(rt_routine_t *r, const rt_stmt_t *s, int section);  /* section for DO only */
void rt_remove(rt_routine_t *r, int index);
bool rt_enabled(const rt_routine_t *r);
void rt_set_enabled(rt_routine_t *r, bool on);

/* Numbers in plain units. */
int32_t rt_secs(const rt_num_t *n);
float   rt_metres(const rt_num_t *n);
float   rt_kmh(const rt_num_t *n);
bool    rt_mac(const char *text, uint8_t mac[6]);

/* Places: one a line, `name lat lon radius`, notes with #. */
#define RT_PLACES 24
typedef struct { char name[24]; double lat, lon; rt_num_t r; } rt_place_t;
int    rt_places_parse(const char *text, size_t len, rt_place_t *out, int cap, rt_err_t *err);
size_t rt_places_write(const rt_place_t *p, int n, char *out, size_t cap);
bool   rt_word_ok(const char *s, size_t cap);              /* a name slot's letters */

#ifdef __cplusplus
}
#endif
#endif
