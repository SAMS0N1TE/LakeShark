/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_DMR_WORKER_H
#define LS_DMR_WORKER_H

#include "ls_dmr_radio.h"
#include "../../apps/modules/star_dmr/star_dmr_voice.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Internal, dedicated task entry. Admission belongs to the TX owner: obtain
 * a channel grant before opening a session. The permit function must be
 * nonblocking and check an existing grant for this tuned frequency. No
 * permit is issued here or exposed to card applications. A revoked grant
 * is a hard stop. For normal release the producer calls voice_finish. */
typedef bool (*ls_dmr_permit_fn)(void *context, uint32_t hz);
esp_err_t ls_dmr_voice_run(star_dmr_voice_t *v, uint32_t hz,
                           ls_dmr_permit_fn permit, void *context);
esp_err_t ls_dmr_voice_run_power(star_dmr_voice_t *v, uint32_t hz, int dbm,
                                 ls_dmr_permit_fn permit, void *context);
#ifdef __cplusplus
}
#endif
#endif
