#ifndef SPEECH_GATE_H
#define SPEECH_GATE_H

/* The one place that decides whether something is said, and when. Holds what
   waits, puts the urgent first, drops repeats and old news. Plain C: the
   caller brings the clock, the lock and the speaker's state. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPEECH_GATE_TEXT 192
#define SPEECH_GATE_WAIT 6
#define SPEECH_GATE_SAID 8

/* Saved as bits by number. Append only. */
typedef enum {
    SPEAK_WEATHER = 0, SPEAK_AIR_EMERGENCY, SPEAK_BATTERY, SPEAK_DRONE, SPEAK_SENTRY, SPEAK_TALKGROUP,
    SPEAK_MESH, SPEAK_AIRCRAFT, SPEAK_UPDATE, SPEAK_PARTY, SPEAK_TIMER, SPEAK_ROUTINE, SPEAK_APP,
    SPEAK_GPS, SPEAK_TRACK, SPEAK_KIND_COUNT
} speak_kind_t;

typedef enum { SPEAK_LOW = 0, SPEAK_NORMAL, SPEAK_URGENT, SPEAK_RANK_COUNT } speak_rank_t;

typedef enum {
    SPEAK_WAITS = 0,      /* taken; it is said when its turn comes */
    SPEAK_NOTHING,        /* no text, or no such kind */
    SPEAK_OFF,            /* this kind is switched off */
    SPEAK_MUTED,          /* the board is muted: it is not kept for later */
    SPEAK_REPEAT,         /* the same words a moment ago, or already waiting */
    SPEAK_FULL,           /* more important things are waiting */
} speak_result_t;

typedef struct {
    char     text[SPEECH_GATE_TEXT];
    uint32_t at_ms, order;
    uint8_t  kind, rank;
    bool     used;
} speak_item_t;

typedef struct {
    uint32_t     on;                        /* a bit per kind */
    uint32_t     order;
    speak_item_t wait[SPEECH_GATE_WAIT];
    struct { uint32_t hash, at_ms; bool used; } said[SPEECH_GATE_SAID];
    uint8_t      said_next;
} speech_gate_t;

typedef struct {
    bool muted;
    bool live;                              /* a transmission is playing */
    int  speaking;                          /* rank of what is being said, -1 for nothing */
} speech_gate_now_t;

typedef struct {
    bool lower;                             /* turn the live audio down first, and up again after */
    bool cut;                               /* stop what is being said first */
} speech_gate_do_t;

/* One observation per second. Require three consecutive GPS observations
   before a change, and rearm battery thresholds after charging. */
typedef struct {
    bool fix, recording;
    uint8_t different, battery;
} speech_field_t;
int speech_fix_change(speech_field_t *s, bool running, bool fixed);
int speech_battery_change(speech_field_t *s, bool powered, int percent);

/* What a board that was never set up says. */
uint32_t speech_gate_defaults(void);
void speech_gate_init(speech_gate_t *g, uint32_t on);
bool speech_gate_is_on(const speech_gate_t *g, speak_kind_t k);
/* Switching a kind off also drops what waits of it. */
void speech_gate_set(speech_gate_t *g, speak_kind_t k, bool on);

speak_result_t speech_gate_offer(speech_gate_t *g, speak_kind_t k, speak_rank_t rank,
                                 const char *text, uint32_t now_ms, bool muted);
/* The next thing to say now, or false. It leaves the queue. */
bool speech_gate_take(speech_gate_t *g, const speech_gate_now_t *s, uint32_t now_ms,
                      speak_item_t *out, speech_gate_do_t *how);
int  speech_gate_waiting(const speech_gate_t *g);

#ifdef __cplusplus
}
#endif

#endif
