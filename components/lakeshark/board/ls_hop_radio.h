/* SPDX-License-Identifier: GPL-3.0-or-later
 * Frequency hopping on the LoRa socket: short FSK packets sent at exact times,
 * each on its own frequency, and a receiver that moves without stopping. */
#ifndef LS_HOP_RADIO_H
#define LS_HOP_RADIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
enum { LS_HOP_BIT_RATE = 31850, LS_HOP_DEVIATION_HZ = 1465, LS_HOP_BYTES = 222,
       LS_HOP_AIR_US = 55762, LS_HOP_LATE_US = 700 };
/* The caller holds the socket lock from begin to end. The antenna stays on the
   transmitter in between. */
esp_err_t ls_hop_tx_begin(uint32_t hz, int dbm);
/* One packet, first bit first, at launch_us (esp_timer). ESP_ERR_TIMEOUT when
   it was too late for this one: nothing went out and the session goes on. Any
   other error closed the session. *late_us is how far past launch it started. */
esp_err_t ls_hop_tx_send(uint32_t hz, const uint8_t *bits, int64_t launch_us, int *late_us);
esp_err_t ls_hop_tx_end(void);
/* How far above the wanted frequency the carrier has to be moved by the
   modulation: the LR2021 only reaches every 122nd hertz. 0 on the SX1262. */
float ls_hop_tx_trim(uint32_t hz);

/* Receive while hopping. want() is asked every millisecond or less with the
   number of pairs handed over so far and answers with the frequency. */
typedef uint32_t (*ls_hop_want_fn)(void *context, uint64_t pairs);
void ls_sx_voice_hop(ls_hop_want_fn want, void *context);   /* before ls_sx_voice_open; NULL ends it */
#endif
