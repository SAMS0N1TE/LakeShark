/* SUB-GHZ: the captures that came from the same sort of sender as one of
   them, laid over each other bit by bit, and what that says about the code:
   the same each time, a few bits changed, or another one with every press. Pure:
   the captures come in as events and a function that reads their edges, so
   the bench runs it on made-up remotes. */
#ifndef SUBGHZ_PRESSES_H
#define SUBGHZ_PRESSES_H

#include "rec_watch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PRESS_CODES 6           /* the opened capture and the five heard last */
#define PRESS_BITS  96

typedef enum {
    PRESS_NOTHING,              /* no code in the capture */
    PRESS_ONE,                  /* one press so far */
    PRESS_FIXED,                /* the same code came again later */
    PRESS_FEW,                  /* a few bits differ: a button, a counter, a reading, noise */
    PRESS_DIFFERENT,            /* several codes; it does not say more */
    PRESS_ROLLING,              /* three codes or more, none came back */
} press_verdict_t;

typedef struct {
    uint32_t id, heard;
    uint8_t n;                  /* bits; 0 where the code is not one of long and short pulses */
    int8_t at;                  /* the column its first bit stands in */
    uint8_t slot;
    uint8_t bit[PRESS_BITS];
} press_code_t;

typedef struct {
    press_verdict_t verdict;
    uint8_t codes, shown;       /* different codes of this sender; those in code[], oldest first */
    uint8_t others;             /* captures of other remotes of the same kind, left out */
    uint8_t cols;               /* columns the bits take */
    uint8_t changes, stays;     /* bits that changed, and bits every code shares */
    uint8_t first, last;        /* the columns the changes lie between */
    uint8_t tally[PRESS_BITS];  /* lap_bits.h */
    press_code_t code[PRESS_CODES];
} press_set_t;

/* `work` holds REC_WATCH_EDGES edges. */
void subghz_presses(press_set_t *out, const rec_watch_event_t *e, int events, int slot,
                    int (*pulses)(uint32_t id, int32_t *us), int32_t *work);
/* What it comes to: a few words, and one line of what that rests on. */
const char *subghz_presses_word(const press_set_t *p);
void subghz_presses_why(const press_set_t *p, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
