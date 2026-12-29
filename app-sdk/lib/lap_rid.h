/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_rid: does this Wi-Fi frame carry a drone's Remote ID?
 *
 *     lap_rid_t r;
 *     if (lap_rid_frame(frame, n, &r)) ...           r.msg, r.len: the ASTM F3411 messages, r.counter, r.via, r.mac
 *
 * Input is a raw 802.11 frame, MAC header first, without radiotap or FCS, as lap_capture_read gives it. A drone sends
 * its Remote ID over Wi-Fi in one of two ways: as a vendor element in a beacon of its own (OUI FA:0B:BC, type 0D), or
 * as a Neighbor Awareness service discovery frame for the service "org.opendroneid.remoteid". Most use channel 6, some
 * channel 149 in the 5 GHz band. r.msg points into the frame and holds one message of 25 bytes or a pack of up to nine:
 * lap_rid_ad wraps it for a reader that takes them from Bluetooth.
 *
 * Whoever sends such a frame says who he is and where. Nothing in it proves that. Receive only, no allocation, every
 * length checked against the frame. The layouts are those of ASTM F3411 and of the Wi-Fi Aware specification; the
 * public Open Drone ID library (Apache-2.0) was used to check them, no code is taken from it.
 * Test: bench/tests/test_lap_rid.c. */
#ifndef LAP_RID_H
#define LAP_RID_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { LAP_RID_BEACON = 1, LAP_RID_NAN = 2 };
typedef struct {
    uint8_t via;                        /* LAP_RID_* */
    uint8_t mac[6];                     /* the sender, as sent */
    uint8_t counter;
    const uint8_t *msg;                 /* in the frame */
    uint8_t len;                        /* 25, or 3 + 25 for each of a pack */
} lap_rid_t;
bool lap_rid_frame(const uint8_t *frame, size_t n, lap_rid_t *out);
/* The same messages as the advertising element a drone sends over Bluetooth (service data, UUID FFFA, code 0D), for a
 * reader that takes those. LAP_RID_AD bytes always hold it; 0 when cap is too small. */
#define LAP_RID_AD 234
size_t lap_rid_ad(const lap_rid_t *r, uint8_t *out, size_t cap);
#ifdef __cplusplus
}
#endif
#endif
