/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "lte_sync.h"

typedef struct {
    unsigned pci, beam, scs_khz, sfn, mib;
    int cfo;
    bool half, barred;
} nr_ssb_t;
size_t nr_ssb_bytes(void);
/* One 16 MS/s signed complex look centred at SS_REF, FR1 Lmax=4.
 * Requires PSS, SSS and a CRC-valid PBCH. No carrier attribution. */
bool nr_ssb_read(const int16_t *iq,unsigned pairs,unsigned scs_khz,void *scratch,
                 nr_ssb_t *out,lte_sync_yield_fn cancel,void *arg);
