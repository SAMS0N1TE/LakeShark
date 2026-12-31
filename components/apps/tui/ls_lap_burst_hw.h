#ifndef LS_LAP_BURST_HW_H
#define LS_LAP_BURST_HW_H

#include "ls_lap_burst.h"
#include <stdatomic.h>

typedef struct {
    ls_lap_burst_t *burst;
    uint32_t hz;
    int gain, radio;
    bool secondary, sx, sx_iq, wdt_watched;
    atomic_bool hold;
    atomic_uint bandwidth_hz;
    uint32_t hang_us, max_us;
    int trigger_tenths_db;
    atomic_bool running, stop;
    atomic_int state, settled, agc;
    uint32_t rate;
    unsigned blocks;
} burst_hw_t;

/* Called on the primary LR2021 detector task. Returns after the drain exits. */
int ls_lap_burst_a_run(burst_hw_t *w);

#endif
