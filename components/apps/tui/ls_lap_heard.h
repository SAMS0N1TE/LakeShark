/* API 2.18: what the board's listening experiments hear, behind lap_hear_*
 * and lap_heard (ls_lap_heard.c). The experiments live in a module: the
 * lap_io worker brings it in when an app asks for the first time. The bench
 * has made-up senders instead (bench/shims/ls_heard_sim.c). */
#ifndef LS_LAP_HEARD_H
#define LS_LAP_HEARD_H
#include <stdbool.h>
#include "experiments/exp_heard.h"
bool ls_lap_heard_service(void);        /* lap_io worker, with the app's slot selected */
void ls_lap_heard_end(void);            /* the app closed: its listening stops */
bool ls_lap_heard_wanted(void);
void ls_lap_heard_set_wake(void (*wake)(void));
#endif
