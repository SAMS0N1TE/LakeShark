/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_STAR_DMR_STREAM_H
#define LS_STAR_DMR_STREAM_H

#include "../../../../app-sdk/include/lap_p25.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One stream per receiver worker. Feed signed discriminator Hz at 15,625 Hz.
 * Config nac contains the colour code in bits 0–3, slot 2 in bit 4, any
 * colour code in bit 5 and any slot in bit 6. Config unit contains the
 * destination ID in its low 24 bits, or zero for any destination. Its
 * LAP_P25_RX_FIXED_CLOCK bit anchors the slot cadence to sync. The sink
 * receives consecutive 16 kHz mono PCM samples synchronously on this worker.
 * Stats use unit and hdu for the full source and destination IDs. */
void star_dmr_stream_reset(const lap_p25_config_t *cfg);
void star_dmr_stream_push(const int16_t *hz, int n, lap_p25_stats_t *stats,
                         void (*emit)(const int16_t *, int));

#ifdef __cplusplus
}
#endif

#endif /* LS_STAR_DMR_STREAM_H */
