/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { PG_FIFO_BYTES = 256, PG_READ_MAX = 4 + PG_FIFO_BYTES };
/* Single owner, inside the app's radio job. Nonzero setup/RSSI/close results
 * are errors. Read returns bytes, zero for empty FIFO, or a negative error.
 * A gap follows the returned bytes on RxDone or a saturated FIFO. */
int pg_lr_open(uint32_t hz, unsigned baud, bool inverted);
/* Scan on the same RX path. Calibrate each new 4 MHz cell, once per open. */
int pg_lr_scan_tune(uint32_t hz, unsigned baud, bool calibrate);
bool pg_lr_preamble(void);
int pg_lr_read(uint8_t buf[PG_READ_MAX], bool *gap_after);
int pg_lr_rssi(int *tenths);
int pg_lr_close(void);
