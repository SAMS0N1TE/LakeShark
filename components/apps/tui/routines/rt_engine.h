/* The engine that runs .lsr rules: facts and events go in, actions come out.

   Pure C with the clock passed in, so a test replays days in seconds and the
   editor's dry run is this same code fed from the day's log. It never reads
   a sensor, a radio or a file: rt_svc.c does that and hands it events. One
   caller at a time (the service holds its lock). */
#ifndef RT_ENGINE_H
#define RT_ENGINE_H

#include "rt_lang.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RT_ROUTINES 32
#define RT_HISTORY  32
#define RT_VARS     16
#define RT_CANDS    6
#define RT_PRESS    50              /* readings of 8 hours */

/* The time, given with every call. local_s is seconds since 1970 in the
   user's own time zone; 0 while the clock isn't set. */
typedef struct { int64_t ms, local_s; } rt_now_t;

/* Where a sighting came from; also the bits of an RT_EV_LISTEN. */
enum { RT_S_BLE, RT_S_WIFI, RT_S_AIR, RT_S_RID, RT_SOURCES };

typedef enum {
    RT_EV_LISTEN,       /* cats: 1 << RT_S_* that are listening now */
    RT_EV_BLE,          /* mac, text name, rssi, cats */
    RT_EV_WIFI,         /* mac, text SSID, rssi, cats */
    RT_EV_DRONE,        /* a Remote ID aircraft: id, text, cats */
    RT_EV_LINK,         /* on joined, text SSID */
    RT_EV_FIX,          /* lat, lon, kmh */
    RT_EV_BATT,         /* n percent, on charging */
    RT_EV_CARD,         /* on in */
    RT_EV_APP,          /* text app id, "" for HOME */
    RT_EV_BOOT,
    RT_EV_P25,          /* id talkgroup, on emergency */
    RT_EV_PAGE,         /* text */
    RT_EV_AIR,          /* id ICAO, lat, lon (on: they are known), n squawk (0 none), text callsign,
                           alt feet above the sea when high */
    RT_EV_MESH,         /* text */
    RT_EV_SPACE,        /* n tenths of a percent of the card free */
    RT_EV_NODE,         /* a mesh node heard: text name, n seconds it was silent before */
    RT_EV_ALERT,        /* a weather radio alert: text */
    RT_EV_PRESS,        /* n tenths of a millibar, id and text the station */
    RT_EV_SAYS,         /* text "app/word", then a space and what it said */
    RT_EVENTS
} rt_ev_kind_t;

typedef struct {
    uint8_t kind, cats;
    bool    on;
    int8_t  rssi;
    uint8_t mac[6];
    uint32_t id;
    int32_t n, alt;
    bool    high;                   /* alt is known */
    double  lat, lon;
    float   kmh;
    char    text[160];              /* as long as a decoded page */
} rt_event_t;

typedef enum { RT_FALSE, RT_TRUE, RT_UNKNOWN } rt_truth_t;

typedef enum {
    RT_O_NONE,
    RT_O_FIRED, RT_O_FAILED,        /* DO ran; FAILED: a step in it did not work */
    RT_O_ELSE, RT_O_EXIT,
    RT_O_IF, RT_O_COOLDOWN, RT_O_HOURS,     /* held back, and by what */
    RT_O_BUSY, RT_O_ASKED, RT_O_SKIPPED, RT_O_ENDED,
    RT_OUTCOMES
} rt_outcome_t;
const char *rt_outcome_word(int outcome);
/* A clock time for reading, as the clock setting has it. The files keep 24 hours. */
extern bool rt_h12;
void rt_clock(char *out, size_t cap, int minute_of_day);

typedef struct {
    int64_t ms, local_s;
    char    name[RT_NAME_CAP];
    uint8_t outcome;
    uint8_t stmt;                   /* the line that held it back or failed */
    uint8_t ok, failed;             /* steps */
    uint16_t times;                 /* the same thing again, folded into one row */
    char    why[80];                /* what set it off */
    char    note[80];               /* what held it back, or a step's result */
} rt_hist_t;

typedef struct {
    uint32_t key;                   /* which device; 0 free */
    uint8_t  src, hits;
    int64_t  first, last;           /* on the source's listening clock */
    int64_t  hit_ms;
    double   lat, lon;              /* where it was first heard, when known */
    bool     placed, passed;
} rt_cand_t;

typedef enum { RT_P_NONE, RT_P_RATE, RT_P_ASK, RT_P_HOME } rt_pend_t;
/* A statement's result the last time the rule was tried or run. */
typedef enum { RT_M_NONE, RT_M_YES, RT_M_NO, RT_M_UNKNOWN } rt_mark_t;

/* Half an hour of a rule's day. */
#define RT_BINS   48
#define RT_BIN_MS 1800000
typedef struct {
    uint8_t ran, held;              /* DO or ELSE ran; it happened and was held back */
    bool    on;                     /* the rule was waiting for it in that time */
} rt_bin_t;
/* The last run, step by step. Tries that were held back since leave it alone. */
typedef struct {
    int64_t  ms, local_s;           /* when it began; ms 0: none */
    uint8_t  section, fail_at;
    uint8_t  how[RT_LINES_MAX];     /* rt_mark_t of each step */
    uint32_t after[RT_LINES_MAX];   /* ms from the beginning to its answer */
    char     why[80], note[64];
} rt_ran_t;

typedef struct {
    rt_routine_t r;
    bool      used, bad;            /* bad: the file did not read; err says why */
    rt_err_t  err;
    char      file[40];
    /* the trigger */
    bool      level, fired_here, exit_due;
    int8_t    known;                /* gps, battery...: -1 nothing seen yet */
    uint8_t   hits;
    rt_cand_t cand[RT_CANDS];
    int64_t   due_ms;               /* time every */
    int32_t   day;                  /* time at: the day it last ran */
    double    lat, lon;             /* gps moved: from here */
    bool      placed;
    struct { int64_t ms; uint8_t hits; } see[RT_LINES_MAX];
    /* running */
    bool      running, later;       /* later: a step is under way, its answer comes */
    uint8_t   section, step, depth;
    uint8_t   ok, failed, fail_at;
    int64_t   resume_ms;
    char      fail_note[64];
    uint8_t   pend, pend_section, pend_depth;
    int64_t   pend_ms;
    char      why[80];              /* of the run or of what waits */
    char      pend_why[80];
    /* for the screen */
    int64_t   cool_ms;              /* rests until */
    int64_t   fired_ms, fired_local_s;
    int64_t   tried_ms;
    uint32_t  fired;
    uint8_t   outcome;
    uint8_t   mark[RT_LINES_MAX];
    rt_ran_t  ran;
    int64_t   bin_at;               /* the half hour, counted from the board's start, bin[] ends in */
    rt_bin_t  bin[RT_BINS];
} rt_slot_t;
/* A rule's last 24 hours, oldest first; the last one is the half hour of `ms`. */
void rt_slot_day(const rt_slot_t *s, int64_t ms, rt_bin_t out[RT_BINS]);

struct rt_engine;
typedef enum { RT_ACT_FAILED, RT_ACT_OK, RT_ACT_LATER } rt_act_t;
typedef struct {
    void *ctx;
    /* Does one action (never wait, var or run: the engine has those), or
       starts it and says how it went later with rt_engine_done. res says why
       when it did not work. */
    rt_act_t (*act)(void *ctx, struct rt_engine *e, int slot, const rt_stmt_t *s, char *res, size_t cap);
    /* The routine wants the screen `app` has: ask the person. */
    void (*ask)(void *ctx, struct rt_engine *e, int slot);
    /* One row was added to the history. */
    void (*note)(void *ctx, struct rt_engine *e, const rt_hist_t *h);
} rt_host_t;

typedef struct rt_engine {
    bool      on;
    bool      metric;               /* how a fact is worded */
    rt_now_t  now, ticked;          /* ticked: at the last rt_engine_tick */
    rt_host_t host;
    int       count;
    rt_slot_t slot[RT_ROUTINES];
    rt_place_t place[RT_PLACES];
    int       places;
    struct { char name[24]; bool on; } var[RT_VARS];
    rt_hist_t hist[RT_HISTORY];     /* newest at head - 1 */
    uint32_t  hists;
    int64_t   next_ms;              /* one firing a second */
    int64_t   listen[RT_SOURCES], alive_ms[RT_SOURCES];
    /* facts */
    bool      have_fix; double lat, lon; float kmh; int64_t fix_ms;
    bool      have_batt, charging; int percent;
    int8_t    card;                 /* -1 not known */
    int       space;                /* tenths of a percent, -1 not known */
    struct { int64_t ms; int32_t v; } press[RT_PRESS];      /* one each 10 min, oldest first */
    uint8_t   presses;
    uint32_t  station;
    char      station_name[12];
    int64_t   press_ms;             /* the latest reading */
    int32_t   press_now;
    bool      joined; char ssid[33];
    char      app[24];              /* "" HOME */
    char      opened[24];           /* the app a routine opened, while it is still there */
} rt_engine_t;

void rt_engine_init(rt_engine_t *e, const rt_host_t *host);
/* Add or replace. `r` may be NULL with err set: a file that did not read. */
int  rt_engine_add(rt_engine_t *e, const char *file, const rt_routine_t *r, const rt_err_t *err);
void rt_engine_set(rt_engine_t *e, int slot, const rt_routine_t *r);
void rt_engine_drop(rt_engine_t *e, int slot);
void rt_engine_places(rt_engine_t *e, const rt_place_t *p, int n);
/* The master switch. On forgets everything seen, so what is already true
   counts as just having happened. */
void rt_engine_power(rt_engine_t *e, rt_now_t now, bool on);

void rt_engine_event(rt_engine_t *e, rt_now_t now, const rt_event_t *ev);
void rt_engine_tick(rt_engine_t *e, rt_now_t now);      /* about once a second */
void rt_engine_answer(rt_engine_t *e, rt_now_t now, int slot, bool take);
/* The answer for the step an act() said RT_ACT_LATER to. */
void rt_engine_done(rt_engine_t *e, rt_now_t now, int slot, bool ok, const char *res);
/* Runs the DO lines now, whatever the trigger and conditions say. */
bool rt_engine_fire(rt_engine_t *e, rt_now_t now, int slot, const char *why);

/* What must be listened to for the rules that are on. */
enum { RT_N_BLE = 1, RT_N_WIFI = 2, RT_N_GPS = 4, RT_N_RID = 8, RT_N_P25 = 16, RT_N_PAGE = 32, RT_N_AIR = 64, RT_N_MESH = 128,
       RT_N_WX = 256, RT_N_PRESS = 512, RT_N_NODE = 1024, RT_N_SPACE = 2048 };
unsigned rt_routine_needs(const rt_routine_t *r);
unsigned rt_engine_needs(const rt_engine_t *e);

/* Whether a WHEN or IF line is true at this moment, and the fact behind it
   ("battery is 54%"). A trigger that is over at once reads RT_FALSE. */
rt_truth_t rt_engine_truth(const rt_engine_t *e, int slot, int stmt, char *fact, size_t cap);
/* 0 the newest. NULL past the end. */
const rt_hist_t *rt_engine_history(const rt_engine_t *e, int back);
bool rt_engine_var(const rt_engine_t *e, const char *name);

double rt_far_m(double lat1, double lon1, double lat2, double lon2);
bool   rt_has(const char *hay, const char *needle);             /* any case */
bool   rt_named(const char *pat, const char *name);             /* any case, * any run */

#ifdef __cplusplus
}
#endif
#endif
