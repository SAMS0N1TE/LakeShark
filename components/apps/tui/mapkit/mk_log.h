/* Where everything on MAP has been: one ring of fixes for all of it, thinned
   so a straight flight is a point a minute and a turn is as many as it takes.
   Pure C. One task writes and one reads; the caller holds them apart. */
#ifndef MK_LOG_H
#define MK_LOG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#elif !defined(EXT_RAM_BSS_ATTR)
#define EXT_RAM_BSS_ATTR
#endif

enum { MK_THINGS = 512, MK_FIXES = 12000, MK_NAME = 14 };
#define MK_NO INT16_MIN                 /* a value or a level nobody sent */

typedef struct {
    uint32_t t;                         /* seconds since the start of the board */
    int32_t lat, lon;                   /* degrees * 1e6 */
    int16_t value, level;               /* metres up or tenths of a knot; tenths of a dBm */
    uint16_t thing, gen;                /* gen tells a thing from the one that had its place before */
} mk_fix;
typedef struct {
    uint64_t id;
    uint32_t first, last, heard;        /* heard: how many times */
    mk_fix kept, before;                /* the last two fixes that went into the ring */
    int32_t lat, lon;
    int16_t value, level;
    uint16_t gen, fixes;
    uint8_t kind, sub, moving;
    char name[MK_NAME];
} mk_thing;
typedef struct {
    mk_thing thing[MK_THINGS];
    mk_fix fix[MK_FIXES];
    uint32_t head;                      /* fixes ever written */
    uint32_t rev;                       /* changes when anything was written */
    int things, at;
} mk_log;

/* Heard again at `t`. The same `t` twice is the same reception. Returns the
   thing's place, or -1 for a fix that is no place on earth. */
int mk_log_put(mk_log *l, uint8_t kind, uint8_t sub, uint64_t id, const char *name, uint32_t t,
               double lat, double lon, int value, int level);
int mk_log_find(const mk_log *l, uint8_t kind, uint8_t sub, uint64_t id);
uint32_t mk_log_oldest(const mk_log *l, uint32_t now);
static inline int mk_log_used(const mk_log *l) { return l->head < MK_FIXES ? (int)l->head : MK_FIXES; }
/* The i-th fix still held, oldest first. NULL once its thing is gone. */
static inline const mk_fix *mk_log_fix(const mk_log *l, int i)
{
    const mk_fix *f = &l->fix[l->head < MK_FIXES ? (uint32_t)i : (l->head + (uint32_t)i) % MK_FIXES];
    return l->thing[f->thing].gen == f->gen ? f : NULL;
}
/* Everything at one moment. `quiet` seconds without a word and a thing is
   off the map; between two fixes it is on the line from one to the other. */
typedef struct { bool on; float lat, lon, course; int16_t value, level; uint32_t age; } mk_at;
int mk_log_at(const mk_log *l, uint32_t t, uint32_t quiet, mk_at *out);
/* One thing's fixes, oldest first, thinned to `max`. */
int mk_log_track(const mk_log *l, int thing, mk_fix *out, int max);
/* One value over the last `span` seconds in n steps; NAN where it was silent. */
void mk_log_curve(const mk_log *l, int thing, bool level, uint32_t now, uint32_t span, uint32_t quiet, float *out, int n);
/* How many things were heard in each of n steps of `span` up to `now`. */
void mk_log_busy(const mk_log *l, uint32_t now, uint32_t span, float *out, int n);
#endif
