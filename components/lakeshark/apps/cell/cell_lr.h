/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_CELL_LR_H
#define LS_CELL_LR_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "radio_endpoint.h"
#ifdef __cplusplus
extern "C" {
#endif
/* The LR2021 as the cell search's receiver. Receive only. It hears the middle
 * 513 kHz of a carrier: which cell, how strong and, on a good signal, its width
 * and antennas. The operator's name needs the whole carrier (HIGH RATE).
 *
 * The chip is MESH's most of the time. A search borrows it and gives it back
 * whenever a message has to go out or another app asks, then carries on. One
 * task owns the chip from open to close, because the driver's leases and
 * sweeps belong to a task; the search calls these from its own and waits. */
bool cell_lr_fitted(void);
/* Whether this screen may keep the chip while MESH waits. */
bool cell_lr_borrows(const char *screen);
/* CELL is on screen: its search comes before what runs in the background. */
void cell_lr_front(bool on);
/* The chip is with MESH or another app, and the search waits for it. */
bool cell_lr_waiting(void);
typedef bool (*cell_lr_cancel_fn)(void *arg);
typedef void (*cell_lr_progress_fn)(unsigned at, unsigned of);
ls_radio_err_t cell_lr_open(cell_lr_cancel_fn cancel, void *arg);
void cell_lr_close(void);
/* n levels evenly over low..high, in dBm, averaged over a few passes. */
ls_radio_err_t cell_lr_levels(uint32_t low, uint32_t high, float *dbm, unsigned n, cell_lr_progress_fn progress);
/* `samples` of complex U8 at 1.92 MS/s centred on hz, at most CELL_LR_SAMPLES.
 * *gain_db is what turns a level in it into dBm, NAN when that was not measured.
 * *whole is false when the chip dropped samples: the window is not usable. */
#define CELL_LR_SAMPLES 153600u
ls_radio_err_t cell_lr_capture(uint32_t hz, uint8_t *iq, size_t samples, float *gain_db, bool *whole);
#ifdef __cplusplus
}
#endif
#endif
