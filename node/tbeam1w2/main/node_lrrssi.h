#pragma once
/* The LR2021 as an RSSI meter, for BUG HUNT and the drone watch: GFSK
 * receive with the 512.8 kHz filter, nothing demodulated. A sub-GHz caller
 * keeps the OLED quiet with job_frame() (its I2C reads as bursts). */
#include <stdbool.h>
#include <stdint.h>
#include "radio.h"

extern int lrr_path;   /* 0 LF, 1 HF, -1 not set up: open again before a look */
static inline bool lrr_hf(uint32_t hz) { return hz >= 1500000000u; }
/* Full setup at hz on its input (switch and front end by radio_apply_n). */
int lrr_open(uint32_t hz);
extern uint16_t lrr_errors;
extern unsigned lrr_retries;   /* setups refused once and tried again */
extern uint32_t lr2021_iq_bad_status;   /* lriq: the last command whose status failed, op << 16 | status */   /* GetErrors after the last lrr_open's setup */
/* One look at hz on the open input: standby, CalibFE when it moved 20 MHz,
 * SetRfFrequency, SetRx, 300 us, GetRssiInst. Tenths of a dBm. */
int lrr_look(uint32_t hz, int *tenths);
/* Retune on the open input and stay in receive, no read: then lrr_now. */
int lrr_tune(uint32_t hz);
/* GetRssiInst now. */
int lrr_now(const lr2021_iq_hal *h, int *tenths);
