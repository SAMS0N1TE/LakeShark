/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#ifdef NODE_BUILTIN
#include "lr433_dec.h"
#else
#include "s4_dec.h"
#endif

/* lr433_plan.h field order. ERT uses the OOK engine. */
typedef struct {
    uint32_t rate, filter_hz, deviation;
    uint16_t sync;
    uint8_t sync_bits;
    uint32_t lead;
    uint8_t lead_bits, bytes;
} s4_sampler_t;

enum { S4_FIFO = 256, S4_NO_RSSI = -32768 };
/* Radio job only. Poll returns a whole frame, 0 when empty or discarded,
 * or a negative bus error. Packet and instantaneous RSSI are tenths of dBm. */
int s4_lr_begin(lr433_in_t kind, uint32_t hz, const s4_sampler_t *cfg);
int s4_lr_poll(uint8_t buf[S4_FIFO], int *packet_rssi);
int s4_lr_rssi(int *tenths);
int s4_lr_end(void);
uint32_t s4_lr_chip_errors(void);   /* irq bits 16..23 << 16 | GetErrors, at the last chip error */
