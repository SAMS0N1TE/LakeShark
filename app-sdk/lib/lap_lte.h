/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LAP_LTE_H
#define LAP_LTE_H
#include "../../components/lakeshark/apps/cell/lte_looks.h"
#ifdef __cplusplus
extern "C" {
#endif
/* One complete, channel-centred CU8 recording. For separate bursts use
 * lte_looks_add with the timestamp of each burst instead. Workspace must
 * be malloc-aligned. No file, radio or live cell book access. */
size_t lap_lte_workspace_size(void);
bool lap_lte_recording(lte_looks_t *out,const uint8_t *iq,size_t pairs,uint32_t rate,
                       void *workspace,size_t bytes,lte_sync_yield_fn cancel,void *arg);
#ifdef __cplusplus
}
#endif
#endif
