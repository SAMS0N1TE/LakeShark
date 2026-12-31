/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_RECEIVER_H
#define PAGERS_RECEIVER_H
#include "lakeshark_app.h"
#include "channels.h"
#include "lap_pager.h"
enum { PAGER_LANES = 3 };         /* channels decoded at the same time */
extern struct pager_receiver {
    bool automatic, holding, replay;
    bool waiting;   /* no I/Q radio free: every one is busy or absent */
    bool chip, inverted;
    int source, polarity;
    bool ended;     /* the replay finished or failed */
    int mode, index, count, peak_db, error, gain, gaps;
    unsigned rate;
    lap_rx_status_t air;            /* of the I/Q session: what came and what was lost */
    uint32_t hz;
    char radio[20], status[64];
    int lanes;                      /* channels decoded now, 1 to PAGER_LANES */
    uint32_t lane_hz[PAGER_LANES];  /* 0: not in use */
    uint32_t reach;                 /* Hz to each side that the I/Q stream measures */
    uint32_t round, round_ms, stops, round_stops; /* AUTO: rounds done, how long and how many stops the last took */
} pager_rx;
void pager_rx_enter(void);
const lap_pager_signal_t *pager_rx_signal(int lane);
void pager_rx_leave(void);
void pager_rx_tick(void);
void pager_rx_manual(uint32_t hz, int mode);
void pager_rx_auto(void);
void pager_rx_fixture(void);
void pager_rx_set_gain(int tenths);
void pager_rx_set_rate(unsigned rate);
enum { PAGER_SRC_AUTO, PAGER_SRC_IQ, PAGER_SRC_CHIP };
enum { PAGER_POL_BOTH, PAGER_POL_NORMAL, PAGER_POL_INVERTED };
void pager_rx_set_source(int source);
void pager_rx_set_polarity(int polarity);
#endif
