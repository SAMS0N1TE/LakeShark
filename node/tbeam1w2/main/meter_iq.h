/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "lr433_dec.h"

#define METER_IQ_RATE 500000u

typedef void (*meter_iq_hit_fn)(void *, const lr433_msg_t *);

/* One contiguous IQ16 LE dwell. No phase, DC or frame state crosses a hop. */
unsigned meter_iq_decode(const uint8_t *iq, size_t pairs, meter_iq_hit_fn hit, void *arg);
