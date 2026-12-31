/* What the watchers saw, thing by thing, and why each did or did not raise an
 * alert: the rule that came nearest and the condition it failed on. And
 * trying a rule's threshold on what was already seen, before it is used.
 *
 * The verdicts here follow the engine's own matching word for word;
 * bench/tests/test_detector_try.c holds the two against each other. A page's
 * text is never kept, only which rules' words were in it. No board calls. */
#ifndef DET_TRY_H
#define DET_TRY_H
#include "det.h"

#define DET_THINGS 48
enum { DET_THING_OBS = 1, DET_THING_SIGNAL, DET_THING_AIR };
typedef struct {
    uint8_t kind;               /* DET_THING_*, 0 empty */
    uint16_t source;
    uint64_t entity;            /* the engine's own key */
    uint64_t words;             /* rules whose words were in the last text */
    union { det_obs_t obs; det_signal_t sig; det_air_t air; } u;    /* as last seen */
    int64_t first, at, raised;  /* raised: when it last made an alert, 0 never */
    uint32_t count;
    int8_t best;                /* the strongest it was, dBm */
    uint16_t nearest_x10_km;
    int32_t lowest_ft;
} det_thing_t;
typedef struct { det_thing_t t[DET_THINGS]; } det_things_t;

/* Take a sighting in, before the engine gets it. The one heard longest ago
   makes room. */
det_thing_t *det_things_obs(det_things_t *m, const det_obs_t *o, int64_t at);
det_thing_t *det_things_signal(det_things_t *m, const det_t *d, const det_signal_t *s, int64_t at);
det_thing_t *det_things_air(det_things_t *m, const det_air_t *a, int64_t at);
/* Newest first into out; how many. */
int det_things_order(const det_things_t *m, uint8_t out[DET_THINGS]);

/* The conditions a sighting failed, one bit each; 0: the rule takes it. */
enum {
    DET_NO_SOURCE = 1, DET_NO_CATEGORY = 2, DET_NO_BAND = 4, DET_NO_LEVEL = 8, DET_NO_RATE = 16, DET_NO_SECTION = 32,
    DET_NO_CHECKED = 64, DET_NO_NUMBER = 128, DET_NO_FREQ = 256, DET_NO_NOVEL = 512, DET_NO_EMERG = 1024, DET_NO_EVENT = 2048,
    DET_NO_WORDS = 4096, DET_NO_SQUAWK = 8192, DET_NO_CALL = 1 << 14, DET_NO_ICAO = 1 << 15, DET_NO_KIND = 1 << 16,
    DET_NO_KM = 1 << 17, DET_NO_ALT = 1 << 18,
};
uint32_t det_why(const det_t *d, unsigned rule, const det_thing_t *t);
/* The rule that takes it, else the one with the fewest conditions failed, a
   rule that is on before one that is off. DET_RULES drone watch's own rule,
   DET_RULES + 1 the built-in one for shared alerts, -1 no rule for its source. */
int det_nearest(const det_t *d, const det_thing_t *t, uint32_t *why);
/* The first failed condition in words: "wants -70 dBm, is -83". */
/* The same as the bare fact, for a list: "-83 under -70 dBm". */
void det_why_brief(const det_t *d, unsigned rule, const det_thing_t *t, uint32_t why, bool metric, char *out, size_t cap);
void det_why_text(const det_t *d, unsigned rule, const det_thing_t *t, uint32_t why, bool metric, char *out, size_t cap);
/* Seconds until this rule may raise the same thing again; 0 now. */
unsigned det_wait_s(const det_t *d, unsigned rule, const det_thing_t *t, int64_t now);

/* ---- a threshold tried and kept --------------------------------------------- */
enum { DET_TUNE_NONE, DET_TUNE_DBM, DET_TUNE_KM, DET_TUNE_FT };
#define DET_ANY_DBM (-110)      /* a level rule at its lowest: any level */
int det_tune_kind(const det_rule_t *r);
void det_tune_range(int kind, int *lo, int *hi, int *step);
int det_tune_get(const det_rule_t *r);
void det_tune_set(det_rule_t *r, int value);
/* A thing on that threshold's scale: its strongest, nearest or lowest.
   False when it is not known. */
bool det_tune_of(int kind, const det_thing_t *t, int *value);
/* How many of the things this rule would take, on or off, at that value; the
   ones that pass all its other conditions in `others`. */
int det_try(const det_t *d, unsigned rule, int value, const det_things_t *m, int *others);

/* The kept values, one a line: "cameras -72". They win over rules.json. */
#define DET_TUNED_BYTES 2048
typedef struct { bool on[DET_RULES]; int32_t file[DET_RULES]; } det_tuned_t;    /* file: what rules.json says */
void det_tuned_start(det_tuned_t *k, const det_t *d);                   /* after every det_parse */
int det_tuned_read(det_tuned_t *k, det_t *d, const char *text, size_t n);   /* how many took hold */
void det_tuned_keep(det_tuned_t *k, det_t *d, unsigned rule, int value);
void det_tuned_drop(det_tuned_t *k, det_t *d, unsigned rule);
size_t det_tuned_write(const det_tuned_t *k, const det_t *d, char *out, size_t cap);
#endif
