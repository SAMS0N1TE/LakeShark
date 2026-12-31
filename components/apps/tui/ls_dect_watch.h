/* What a listener learns about the DECT cordless phones round it: which bases
   there are, how loud, in which slots of which carrier they speak, what they
   say they can do, and whether a handset is talking to them. From the
   A-fields alone (ls_dect.h): identities and system information, sent in
   clear. Speech is in the B-field, which never gets here.

   Two halves. ls_dect_rx_t turns a receiver's bits and level readings into
   bursts, each with its place in the 10 ms frame; ls_dect_watch_t learns from
   the bursts. Neither knows a radio, a task or a screen.
   Tests: bench/tests/test_dect.c.

   A place in the frame is a phase: bits since a frame of the listener's own
   clock began, 0 to 11519. A base's bursts keep their phase from frame to
   frame, whatever carrier it is heard on, which is how a burst that carries
   no name is told apart from another base's. */
#ifndef LS_DECT_WATCH_H
#define LS_DECT_WATCH_H

#include "ls_dect.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_DECT_NO_DBM (-128)

typedef struct {
    uint64_t a;
    uint32_t ms;
    uint16_t phase;             /* of its first bit */
    uint8_t car;
    int8_t dbm;                 /* LS_DECT_NO_DBM: no reading fell into it */
    bool pp, ok;                /* a handset's; its CRC is right */
} ls_dect_burst_t;
typedef void (*ls_dect_burst_fn)(void *ctx, const ls_dect_burst_t *b);

/* ---- receiving */

typedef struct {
    ls_dect_sr_t sr;
    uint64_t pos;               /* the next bit, in the listener's time */
    bool on;
    uint8_t car;
    struct { uint64_t pos; float dbm; } lv[8];
    unsigned nlv;
    struct { uint64_t pos, a; float dbm; bool pp; } wait[4];
    int nwait;
    uint64_t aim;               /* where a level is wanted; 0: nowhere */
    ls_dect_burst_fn out;
    void *ctx;
} ls_dect_rx_t;
void ls_dect_rx_begin(ls_dect_rx_t *r, int car, ls_dect_burst_fn out, void *ctx);
/* `n` bytes, the last of them in at `end_us`; `cut`: they do not continue the
   ones before. */
void ls_dect_rx_bits(ls_dect_rx_t *r, const uint8_t *d, size_t n, bool cut, int64_t end_us);
/* The receiver's level, read at `us`. A burst gets the strongest that fell into it. */
void ls_dect_rx_level(ls_dect_rx_t *r, float dbm, int64_t us);
/* When to read it next: the middle of a burst that is due again and went by
   without a reading, 0 for none. The frame is 10 ms on the dot, so a reader in
   step with a tick would miss the same bursts for minutes. */
int64_t ls_dect_rx_level_at(const ls_dect_rx_t *r);
/* Hands over what still waits for a level. */
void ls_dect_rx_end(ls_dect_rx_t *r);

/* ---- learning */

#define LS_DECT_BASES 16
#define LS_DECT_BEARERS 48
#define LS_DECT_HIST 120
#define LS_DECT_CALL_MS 6000u
#define LS_DECT_KEEP_MS 8000u

typedef struct {
    uint64_t rfpi;
    uint32_t first_ms, last_ms;
    uint32_t bursts, handset;           /* its own, and its handsets' */
    uint32_t kind[8];                   /* its own by tail (LS_DECT_NT ...) */
    uint32_t pp_ms, pp_first_ms;        /* the handset bursts of this call */
    uint32_t pp_run;
    int8_t dbm, best;
    uint8_t car;
    bool numbered, has_caps, has_cars;
    uint16_t frame0;                    /* the phase of its slot 0, once numbered */
    uint16_t hlc, cars;
    int8_t visit;                       /* strongest in the visit going on */
    int8_t hist[LS_DECT_HIST];          /* strongest of each visit it was heard in */
    uint32_t nhist;
} ls_dect_base_t;

/* One place in the frame, on one carrier, that somebody speaks in. */
typedef struct {
    uint32_t last_ms;
    uint32_t early;                     /* bursts before its base was named, */
    uint64_t told[2];                   /* and what they told of it, plus one: Qt heads 0 or 1, and 3 */
    uint16_t told_at;                   /* the phase of the first of those */
    uint16_t phase, n;
    int8_t base;                        /* index, -1 not known */
    int8_t dbm;                         /* strongest of the visit going on */
    uint8_t car;
    bool used, pp;
    uint8_t full;                       /* percent of the frames of the last whole visit */
    int8_t level;                       /* and its strongest there */
} ls_dect_bearer_t;

typedef struct {
    uint32_t heard_ms, last_ms;         /* listened altogether; the last visit's end */
    uint32_t visits, bursts, handset, bad;
    int8_t top, mean;                   /* of the level in the last visit, bursts or not */
    int8_t hist[LS_DECT_HIST];          /* top, visit by visit */
} ls_dect_car_t;

typedef struct {
    ls_dect_base_t base[LS_DECT_BASES];
    int nbase;
    bool more;                          /* others were heard, with no room for them */
    ls_dect_bearer_t bearer[LS_DECT_BEARERS];
    ls_dect_car_t car[LS_DECT_CARS];
    uint32_t bursts, handset;           /* right ones, of all */
} ls_dect_watch_t;

void ls_dect_reset(ls_dect_watch_t *w);
void ls_dect_burst(ls_dect_watch_t *w, const ls_dect_burst_t *b);
/* A carrier was listened to for `ms` up to `now`; its level over that. */
void ls_dect_visit(ls_dect_watch_t *w, int car, uint32_t ms, int top, int mean, uint32_t now);
/* The slot of a base's burst at this phase by the base's own count; -1 before it told. */
int  ls_dect_base_slot(const ls_dect_base_t *b, uint16_t phase);
/* The slots of all as one frame: counted as the busiest base that told its
   slot numbers counts them. False: nobody told, slot 0 is where the first one speaks. */
bool ls_dect_frame(const ls_dect_watch_t *w, uint16_t *frame0, int *base);
static inline int ls_dect_slot_at(uint16_t phase, uint16_t frame0)
{
    return (int)((phase + LS_DECT_FRAME - frame0 + LS_DECT_SLOT / 2) % LS_DECT_FRAME / LS_DECT_SLOT);
}
/* Handset bursts came for it a moment ago: a call, or a handset signing in. */
bool ls_dect_in_call(const ls_dect_base_t *b, uint32_t now);
int  ls_dect_find(const ls_dect_watch_t *w, uint64_t rfpi);

#ifdef __cplusplus
}
#endif
#endif
