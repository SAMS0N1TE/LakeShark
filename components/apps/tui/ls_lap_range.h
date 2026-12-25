/* API 2.21: how far another board is, by the round trip time the LR2021
 * measures (radio/ls_range.h), behind lap_range_* (ls_lap_range.c). On the
 * bench the other board is made up (bench/shims/ls_range_sim.c). */
#ifndef LS_LAP_RANGE_H
#define LS_LAP_RANGE_H
#include <stdbool.h>
void ls_lap_range_end(void);            /* the app closed: the radio goes back */
bool ls_lap_range_service(void);        /* bench: one step a frame; the board has a task */
#endif
