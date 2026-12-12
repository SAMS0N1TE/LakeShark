#ifndef LS_NXDN_SYMSYNC_H
#define LS_NXDN_SYMSYNC_H

#include "../dmr/dmr.h"

typedef dmr_symsync_t nxdn_symsync_t;
typedef dmr_symbol_t nxdn_symbol_t;

void nxdn_symsync_reset(nxdn_symsync_t *s, float samples_per_symbol);
bool nxdn_symsync_push(nxdn_symsync_t *s, float x, nxdn_symbol_t *out);
float nxdn_symsync_sample(const nxdn_symsync_t *s, uint32_t at, float frac);

#endif
