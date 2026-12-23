/* What the experiments hear, as records an app can copy (lap_heard, API
   2.18). One table: ls_lap_heard.c reads it whether the experiments are a
   module or built in, and never needs their headers. */
#ifndef LS_EXP_HEARD_H
#define LS_EXP_HEARD_H
#include <stdbool.h>
#include <stddef.h>
#include "../../../../app-sdk/include/lakeshark_app.h"
typedef struct {
    bool (*start)(int what);                /* asks its worker; returns at once */
    void (*stop)(void);
    /* What runs or was asked to, a LAP_HEAR_*, 0 nothing, -1 an experiment
       apps do not have; and `what` in words (0: the one that runs). */
    int (*state)(int what, bool *busy, char *text, size_t n);
    int (*list)(int what, lap_heard_t *out, int max, size_t size);
} exp_heard_api_t;
extern const exp_heard_api_t exp_heard_api;
#endif
