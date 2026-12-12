/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_RECEIVER_H
#define PAGERS_RECEIVER_H
#include "channels.h"
#include "decoder.h"
extern struct pager_receiver {
    bool automatic, holding, replay;
    bool waiting;   /* no I/Q radio free: every one is busy or absent */
    bool chip, inverted;
    int source, polarity;
    bool ended;     /* the replay finished or failed */
    int mode, index, count, peak_db, error, gain, gaps;
    unsigned rate;
    uint32_t hz;
    char radio[20], status[48];
} pager_rx;
void pager_rx_enter(void);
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
